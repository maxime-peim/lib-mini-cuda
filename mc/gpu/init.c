/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/init.c — mc_driver_init, libmc's cuInit, and the process state it
 * builds: the process-wide RM root client, UVM, and each GPU's objects, made in
 * the order libcuda makes them.  The order is measured in libcuda-research,
 * reverse/parity/cards/init/cuInit.md ("Process-wide steps", "Per-GPU block,
 * once per attached GPU, in probe order", "Tail, after both GPU blocks"), on
 * two A2s.  The device queries (device.c) and the contexts (mc__gpu_acquire)
 * read that state through the accessors in gpu/init.h.
 *
 * libmc replays cuInit because the RM-side state and the object numbering must
 * match libcuda's: that is the parity goal.  So most controls are issued for
 * their effect on RM and their outputs are discarded, and every handle libcuda
 * takes is taken, even where libmc makes no object for it.
 *
 * Calls libcuda makes that the open driver does not define (0x20810108,
 * 0x20808159, 0x20808162, the NV2081 binary API object) are not made.  Their
 * handle numbers are still taken, so the rest keeps libcuda's numbering.  The
 * PROT_NONE reservation libcuda makes at cuInit for its stream aliases is made
 * as the VA pool (va_pool_up), sized by the visible GPUs.  The RM reservation of
 * the low 0xfb000000 bytes is made (reserve_low_va).
 *
 * Each step is load-bearing or mimicry.  A load-bearing step makes an object,
 * changes RM's state, or answers something libmc uses (the probed ids, the
 * minor, the heap size, the UUID, the name, the architecture, the GR geometry):
 * its failure fails mc_driver_init.  A mimicry step is a query made only
 * because libcuda makes it, its answer dropped: refused, it warns and init
 * goes on (mimic), since nothing libmc does depends on it.
 */

#include "gpu/init.h"

#include "base/limits.h"
#include "base/log.h"
#include "base/page.h"
#include "driver/devnode.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/device_table.h"
#include "gpu/process.h"
#include "gpu/state.h"
#include "gpu/vaspace.h"
#include "hal/detect.h"

#include <nvtypes.h>

#include <class/cl0000.h> /* NV01_ROOT */
#include <class/cl0070.h> /* NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS */
#include <class/cl0080.h> /* NV01_DEVICE_0 */
#include <class/cl00de.h> /* RM_USER_SHARED_DATA */
#include <class/cl2080.h> /* NV20_SUBDEVICE_0 */
#include <class/cl503b.h> /* NV50_P2P */
#include <class/cl503c.h> /* NV50_THIRD_PARTY_P2P */
#include <class/cl50a0.h> /* NV50_MEMORY_VIRTUAL */
#include <class/cl90e6.h> /* GF100_SUBDEVICE_MASTER */
#include <class/cl90f1.h> /* FERMI_VASPACE_A */
#include <class/clc461.h> /* TURING_USERMODE_A */
#include <class/clcb33.h> /* NV_CONFIDENTIAL_COMPUTE */
#include <ctrl/ctrl0000/ctrl0000client.h>
#include <ctrl/ctrl0000/ctrl0000gpu.h>
#include <ctrl/ctrl0000/ctrl0000syncgpuboost.h>
#include <ctrl/ctrl0000/ctrl0000system.h>
#include <ctrl/ctrl0080/ctrl0080fb.h>
#include <ctrl/ctrl0080/ctrl0080gpu.h>
#include <ctrl/ctrl0080/ctrl0080host.h>
#include <ctrl/ctrl2080/ctrl2080bus.h>
#include <ctrl/ctrl2080/ctrl2080ce.h>
#include <ctrl/ctrl2080/ctrl2080fb.h>
#include <ctrl/ctrl2080/ctrl2080gpu.h>
#include <ctrl/ctrl2080/ctrl2080gr.h>
#include <ctrl/ctrl2080/ctrl2080grmgr.h>
#include <ctrl/ctrl2080/ctrl2080gsp.h>
#include <ctrl/ctrl2080/ctrl2080mc.h>
#include <ctrl/ctrl2080/ctrl2080nvlink.h>
#include <ctrl/ctrl2080/ctrl2080perf.h>
#include <ctrl/ctrl2080/ctrl2080rc.h>
#include <ctrl/ctrl503c.h>
#include <ctrl/ctrl90e6.h>
#include <ctrl/ctrlcb33.h>
#include <nv-ioctl.h>  /* nv_ioctl_card_info_t */
#include <nvCpuUuid.h> /* NV_UUID_LEN */
#include <nvlimits.h>  /* NV_MAX_DEVICES */
#include <nvos.h>      /* NV_VASPACE_ALLOCATION_PARAMETERS */
#include <nvstatus.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* One control of libcuda's sequence whose output libmc does not use.  `size`
 * is the driver's parameter struct, which RM checks exactly. */
typedef struct {
    NvU32 cmd;
    NvU32 size;
} ctrl_t;

#define CTRL(cmd, type) {(cmd), sizeof(type)}
/* A control whose RM interface takes no parameter struct. */
#define CTRL0(cmd) {(cmd), 0}

mc_gpu_state_t mc__drv = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .ctl_fd = -1,
    .uvm_fd = -1,
    .uvm_mm_fd = -1,
    .next_handle = 3,
};

static NV_STATUS ctrl_call(NvHandle obj, NvU32 cmd, void *params, NvU32 size) {
    return mc__rm_control(mc__drv.ctl_fd, mc__drv.client, obj, cmd, params, size);
}

/* A mimicry query's status: a refusal warns and counts as done, since libmc
 * drops the answer. */
static NV_STATUS mimic(NV_STATUS st, NvU32 cmd, NvHandle obj) {
    if (st != NV_OK) {
        MC_WARN_LOG("cuInit query 0x%x on 0x%x refused (0x%x); its answer is not used, "
                    "continuing",
                    cmd, obj, st);
    }

    return NV_OK;
}

/* Issue each control of `list` against `obj`, in order.  The parameters are
 * zeroed on purpose: the outputs are not kept.  `fatal` for controls issued
 * for their effect on RM, which stop at the first failure; the queries libcuda
 * makes are mimicry, and a refused one is skipped. */
static NV_STATUS issue_ctrls(NvHandle obj, const ctrl_t *list, size_t n, bool fatal) {
    for (size_t i = 0; i < n; i++) {
        void *params = nullptr;
        NV_STATUS st;

        if (list[i].size != 0) {
            params = calloc(1, list[i].size);
            if (params == nullptr) {
                return NV_ERR_NO_MEMORY;
            }
        }

        st = ctrl_call(obj, list[i].cmd, params, list[i].size);
        free(params);
        if (st != NV_OK && fatal) {
            MC_ERROR_LOG("cuInit control 0x%x on 0x%x: 0x%x", list[i].cmd, obj, st);
            return st;
        }

        (void)mimic(st, list[i].cmd, obj);
    }

    return NV_OK;
}

#define ISSUE_CTRLS(obj, list) issue_ctrls((obj), (list), sizeof(list) / sizeof((list)[0]), false)
#define ISSUE_ACTIONS(obj, list) issue_ctrls((obj), (list), sizeof(list) / sizeof((list)[0]), true)

/* One step of a stage: runs `call` only while the stage's status `st` is still
 * NV_OK, so a stage reads as the list of calls it makes. */
#define STEP(call)                                                                                 \
    do {                                                                                           \
        if (st == NV_OK) {                                                                         \
            st = (call);                                                                           \
        }                                                                                          \
    } while (0)

/* ---- Process-wide steps: cuInit before any GPU -------------------------- */

/* libcuda's two inherited share policies on the process client, as captured
 * (cuInit/first): DUP_OBJECT, then DEBUG composed, both PID-typed with the
 * client as target.  UVM dups the GPU VA space out of this client; a zeroed
 * policy leaves that dup refused (NV_ERR_INSUFFICIENT_PERMISSIONS). */
static NV_STATUS share_policies(void) {
    static const struct {
        NvU32 right;
        NvU8 action;
    } policy[] = {
        {RS_ACCESS_DUP_OBJECT, 0},
        {RS_ACCESS_DEBUG, RS_SHARE_ACTION_FLAG_COMPOSE},
    };

    NV_STATUS st = NV_OK;

    for (size_t i = 0; st == NV_OK && i < NV_ARRAY_ELEMENTS(policy); i++) {
        NV0000_CTRL_CLIENT_SET_INHERITED_SHARE_POLICY_PARAMS p = {
            .sharePolicy =
                {
                    .target = mc__drv.client,
                    .type = RS_SHARE_TYPE_PID,
                    .action = policy[i].action,
                },
        };

        RS_ACCESS_MASK_ADD(&p.sharePolicy.accessMask, policy[i].right);
        st = ctrl_call(mc__drv.client, NV0000_CTRL_CMD_CLIENT_SET_INHERITED_SHARE_POLICY, &p,
                       sizeof(p));
    }

    return st;
}

static const ctrl_t root_after_cc_ctrls[] = {
    CTRL(NV0000_CTRL_CMD_SYSTEM_GET_FEATURES, NV0000_CTRL_SYSTEM_GET_FEATURES_PARAMS),
};

/* libmc's own guard, before any other ioctl: every other ioctl's layout is
 * the release's.  libcuda makes no such check. */
static NV_STATUS check_driver_version(void) {
    char loaded[NV_RM_API_VERSION_STRING_LENGTH] = {};
    mc_rm_version_result_t version = mc__rm_check_driver_version(
        mc__drv.ctl_fd, MC_NVIDIA_DRIVER_VERSION, loaded, sizeof(loaded));

    if (version == MC_RM_VERSION_MISMATCH) {
        MC_ERROR_LOG("NVIDIA driver version mismatch: libmc targets %s, loaded %s",
                     MC_NVIDIA_DRIVER_VERSION, loaded);
        return NV_ERR_LIB_RM_VERSION_MISMATCH;
    }

    return version == MC_RM_VERSION_OK ? NV_OK : NV_ERR_OPERATING_SYSTEM;
}

/* SYS_PARAMS, then the card table (CARD_INFO): libcuda makes this pair twice
 * before the process client exists, around its version client.  Without a
 * readable block size (a sandbox, no memory hotplug) libcuda sends no
 * SYS_PARAMS and still reads the cards. */
static NV_STATUS sys_and_cards(void) {
    uint64_t memblock = mc__memblock_bytes(MC_MEMBLOCK_PATH);

    if (memblock != 0) {
        NV_STATUS st = mc__rm_sys_params(mc__drv.ctl_fd, memblock);

        if (st != NV_OK) {
            return st;
        }
    }

    return mc__rm_card_table(mc__drv.ctl_fd, mc__drv.cards);
}

/* The card at /dev/nvidia<minor>, from the table sys_and_cards read. */
static const nv_ioctl_card_info_t *card_for_minor(uint32_t minor) {
    for (size_t i = 0; i < NV_MAX_DEVICES; i++) {
        if (mc__drv.cards[i].valid && mc__drv.cards[i].minor_number == minor) {
            return &mc__drv.cards[i];
        }
    }

    return nullptr;
}

/* Process client and its first objects: everything before the GPU probe. */
static NV_STATUS process_objects(NvHandle *cc_out) {
    NvHandle probe = 0;
    NV0000_CTRL_SYSTEM_GET_BUILD_VERSION_PARAMS build = {};
    NV_CONFIDENTIAL_COMPUTE_ALLOC_PARAMS cc = {};
    NV_STATUS st;

    st = check_driver_version();
    if (st == NV_OK) {
        st = sys_and_cards();
    }

    if (st != NV_OK) {
        return st;
    }

    /* The version client: a throwaway, freed before anything else. */
    st = mc__rm_alloc_root(mc__drv.ctl_fd, &probe);
    if (st != NV_OK) {
        return st;
    }

    st = mimic(mc__rm_control(mc__drv.ctl_fd, probe, probe,
                              NV0000_CTRL_CMD_SYSTEM_GET_BUILD_VERSION, &build, sizeof(build)),
               NV0000_CTRL_CMD_SYSTEM_GET_BUILD_VERSION, probe);
    mc__rm_free_handle(mc__drv.ctl_fd, probe, probe, probe, "version client");

    st = sys_and_cards();
    if (st != NV_OK) {
        return st;
    }

    st = mc__rm_alloc_root(mc__drv.ctl_fd, &mc__drv.client);
    if (st != NV_OK) {
        return st;
    }

    st = share_policies();
    if (st != NV_OK) {
        return st;
    }

    *cc_out = mc__gpu_take_handle();
    st = mc__gpu_alloc_as(mc__drv.client, NV_CONFIDENTIAL_COMPUTE, &cc, *cc_out);
    if (st != NV_OK) {
        return st;
    }

    return ISSUE_CTRLS(mc__drv.client, root_after_cc_ctrls);
}

/* UVM's two fds, then whether the GPUs can reach pageable memory. */
static NV_STATUS uvm_up(void) {
    NV_STATUS st = mc__uvm_open(&mc__drv.uvm_fd, &mc__drv.uvm_mm_fd);

    if (st == NV_OK) {
        st = mc__uvm_pageable_mem_access(mc__drv.uvm_fd, &mc__drv.uvm_pageable);
    }

    return st;
}

/* The probe and attach of every GPU the driver lists, in the order libcuda
 * makes them.  `ids` gets the probed gpuIds in probe order. */
static NV_STATUS probe_and_attach(NvHandle cc, NvU32 *ids, int *n_ids) {
    NV0000_CTRL_GPU_GET_PROBED_IDS_PARAMS probed = {};
    NV0000_SYNC_GPU_BOOST_GROUP_INFO_PARAMS boost = {};
    NV0000_CTRL_GPU_ATTACH_IDS_PARAMS attach = {};
    NV_CONF_COMPUTE_CTRL_CMD_SYSTEM_GET_CAPABILITIES_PARAMS cc_caps = {};
    NV0000_CTRL_GPU_GET_ACTIVE_DEVICE_IDS_PARAMS active = {};
    NV_STATUS st;

    st = ctrl_call(mc__drv.client, NV0000_CTRL_CMD_GPU_GET_PROBED_IDS, &probed, sizeof(probed));
    if (st != NV_OK) {
        return st;
    }

    for (int i = 0; i < NV0000_CTRL_GPU_MAX_PROBED_GPUS; i++) {
        if (probed.gpuIds[i] == NV0000_CTRL_GPU_INVALID_ID) {
            break;
        }

        if (*n_ids == MC_MAX_DEVICES) {
            MC_ERROR_LOG("more than %d GPUs probed", MC_MAX_DEVICES);
            return NV_ERR_INSUFFICIENT_RESOURCES;
        }

        ids[(*n_ids)++] = probed.gpuIds[i];
    }

    (void)mimic(
        ctrl_call(mc__drv.client, NV0000_CTRL_CMD_SYNC_GPU_BOOST_GROUP_INFO, &boost, sizeof(boost)),
        NV0000_CTRL_CMD_SYNC_GPU_BOOST_GROUP_INFO, mc__drv.client);

    /* libcuda attaches every probed GPU, one call per id. */
    for (int i = 0; i < *n_ids; i++) {
        memset(attach.gpuIds, 0xff, sizeof(attach.gpuIds));
        attach.gpuIds[0] = ids[i];
        st = ctrl_call(mc__drv.client, NV0000_CTRL_CMD_GPU_ATTACH_IDS, &attach, sizeof(attach));
        if (st != NV_OK) {
            return st;
        }
    }

    (void)mimic(
        ctrl_call(cc, NV_CONF_COMPUTE_CTRL_CMD_SYSTEM_GET_CAPABILITIES, &cc_caps, sizeof(cc_caps)),
        NV_CONF_COMPUTE_CTRL_CMD_SYSTEM_GET_CAPABILITIES, cc);
    return mimic(ctrl_call(mc__drv.client, NV0000_CTRL_CMD_GPU_GET_ACTIVE_DEVICE_IDS, &active,
                           sizeof(active)),
                 NV0000_CTRL_CMD_GPU_GET_ACTIVE_DEVICE_IDS, mc__drv.client);
}

/* ---- Per-GPU steps --------------------------------------------------- */

/* Controls libcuda issues on the client or device with no input, whose
 * output libmc does not keep (cards/init/cuInit.md, per-GPU blocks). */
static const ctrl_t dev_host_ctrls[] = {
    CTRL(NV0080_CTRL_CMD_HOST_GET_CAPS_V2, NV0080_CTRL_HOST_GET_CAPS_V2_PARAMS),
    CTRL(NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2, NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS),
    CTRL(NV0080_CTRL_CMD_GPU_GET_NUM_SUBDEVICES, NV0080_CTRL_GPU_GET_NUM_SUBDEVICES_PARAMS),
};

static const ctrl_t dev_virt_ctrls[] = {
    CTRL(NV0080_CTRL_CMD_GPU_GET_VIRTUALIZATION_MODE,
         NV0080_CTRL_GPU_GET_VIRTUALIZATION_MODE_PARAMS),
};

static const ctrl_t sub_pci_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_BUS_GET_PCI_INFO, NV2080_CTRL_BUS_GET_PCI_INFO_PARAMS),
};

static const ctrl_t sub_pci_bar_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_BUS_GET_PCI_BAR_INFO, NV2080_CTRL_BUS_GET_PCI_BAR_INFO_PARAMS),
    CTRL(NV2080_CTRL_CMD_BUS_GET_PCIE_SUPPORTED_GPU_ATOMICS,
         NV2080_CTRL_CMD_BUS_GET_PCIE_SUPPORTED_GPU_ATOMICS_PARAMS),
    CTRL(NV2080_CTRL_CMD_GPU_QUERY_ECC_STATUS, NV2080_CTRL_GPU_QUERY_ECC_STATUS_PARAMS),
};

static const ctrl_t sub_engine_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_GPU_GET_ENGINES_V2, NV2080_CTRL_GPU_GET_ENGINES_V2_PARAMS),
    CTRL(NV2080_CTRL_CMD_GPU_GET_SIMULATION_INFO, NV2080_CTRL_GPU_GET_SIMULATION_INFO_PARAMS),
};

static const ctrl_t client_memop_ctrls[] = {
    CTRL(NV0000_CTRL_CMD_GPU_GET_MEMOP_ENABLE, NV0000_CTRL_GPU_GET_MEMOP_ENABLE_PARAMS),
};

/* Capability tables read before the copy engines, and the rest after them. */
static const ctrl_t sub_caps_head_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_GR_GET_CAPS_V2, NV2080_CTRL_GR_GET_CAPS_V2_PARAMS),
    CTRL(NV2080_CTRL_CMD_CE_GET_ALL_CAPS, NV2080_CTRL_CE_GET_ALL_CAPS_PARAMS),
};

static const ctrl_t sub_caps_tail_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_GPU_GET_COMPUTE_POLICY_CONFIG,
         NV2080_CTRL_GPU_GET_COMPUTE_POLICY_CONFIG_PARAMS),
    CTRL(NV2080_CTRL_CMD_GPU_GET_SKYLINE_INFO, NV2080_CTRL_GPU_GET_SKYLINE_INFO_PARAMS),
    CTRL(NV2080_CTRL_CMD_GR_GET_GLOBAL_SM_ORDER, NV2080_CTRL_GR_GET_GLOBAL_SM_ORDER_PARAMS),
    CTRL(NV2080_CTRL_CMD_GRMGR_GET_GR_FS_INFO, NV2080_CTRL_GRMGR_GET_GR_FS_INFO_PARAMS),
};

/* measured: A2 615.71.09; varies with the board's copy engines (the H100
 * also asks for COPY4).
 * The PCE mask and the LCE shim of copy engines 0xb and 0xc (the engine types
 * libcuda asks for, captured), each by ceEngineType. */
static NV_STATUS ce_engines(NvHandle sub) {
    static const NvU32 engine_types[] = {0xb, 0xc};
    NV_STATUS st = NV_OK;

    for (NvU32 i = 0; st == NV_OK && i < NV_ARRAY_ELEMENTS(engine_types); i++) {
        NV2080_CTRL_CE_GET_CE_PCE_MASK_PARAMS pce = {.ceEngineType = engine_types[i]};
        NV2080_CTRL_CE_GET_LCE_SHIM_INFO_PARAMS shim = {.ceEngineType = engine_types[i]};

        st = mimic(ctrl_call(sub, NV2080_CTRL_CMD_CE_GET_CE_PCE_MASK, &pce, sizeof(pce)),
                   NV2080_CTRL_CMD_CE_GET_CE_PCE_MASK, sub);
        st = mimic(ctrl_call(sub, NV2080_CTRL_CMD_CE_GET_LCE_SHIM_INFO, &shim, sizeof(shim)),
                   NV2080_CTRL_CMD_CE_GET_LCE_SHIM_INFO, sub);
    }

    return st;
}

static const ctrl_t dev_fb_caps_ctrls[] = {
    CTRL(NV0080_CTRL_CMD_FB_GET_CAPS_V2, NV0080_CTRL_FB_GET_CAPS_V2_PARAMS),
};

/* CLIENT_GET_ADDR_SPACE_TYPE for an object about to be mapped, with the map
 * flags libcuda passes (captured: 0x80002 for the usermode window, 0x80001 for
 * the shared data). */
static NV_STATUS addr_space_type(NvHandle object, NvU32 map_flags) {
    NV0000_CTRL_CLIENT_GET_ADDR_SPACE_TYPE_PARAMS p = {
        .hObject = object,
        .mapFlags = map_flags,
    };
    return mimic(
        ctrl_call(mc__drv.client, NV0000_CTRL_CMD_CLIENT_GET_ADDR_SPACE_TYPE, &p, sizeof(p)),
        NV0000_CTRL_CMD_CLIENT_GET_ADDR_SPACE_TYPE, mc__drv.client);
}

static const ctrl_t master_ctrls[] = {
    CTRL(NV90E6_CTRL_CMD_MASTER_GET_VIRTUAL_FUNCTION_ERROR_CONT_INTR_MASK,
         NV90E6_CTRL_MASTER_GET_VIRTUAL_FUNCTION_ERROR_CONT_INTR_MASK_PARAMS),
};

static const ctrl_t sub_gsp_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_GSP_GET_FEATURES, NV2080_CTRL_GSP_GET_FEATURES_PARAMS),
};

static const ctrl_t sub_name_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_GPU_GET_SHORT_NAME_STRING, NV2080_CTRL_GPU_GET_SHORT_NAME_STRING_PARAMS),
};

static const ctrl_t sub_mode_rules_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_GPU_QUERY_COMPUTE_MODE_RULES,
         NV2080_CTRL_GPU_QUERY_COMPUTE_MODE_RULES_PARAMS),
};

/* NV2080_CTRL_CMD_FB_GET_INFO_V2 with the index list libcuda sends (captured
 * inputs, cards/init/cuInit.md).  `data` receives the answers when non-null;
 * the first answer is the heap size in KiB when index 8 leads the list. */
static NV_STATUS fb_get(NvHandle sub, const NvU32 *index, NvU32 n, NvU32 *data) {
    NV2080_CTRL_FB_GET_INFO_V2_PARAMS p = {.fbInfoListSize = n};
    NV_STATUS st;

    for (NvU32 i = 0; i < n; i++) {
        p.fbInfoList[i].index = index[i];
    }

    st = ctrl_call(sub, NV2080_CTRL_CMD_FB_GET_INFO_V2, &p, sizeof(p));
    if (data == nullptr) {
        return mimic(st, NV2080_CTRL_CMD_FB_GET_INFO_V2, sub);
    }

    if (st == NV_OK) {
        for (NvU32 i = 0; i < n; i++) {
            data[i] = p.fbInfoList[i].data;
        }
    }

    return st;
}

/* NV2080_CTRL_CMD_BUS_GET_INFO_V2 with the index list libcuda sends. */
static NV_STATUS bus_get(NvHandle sub, const NvU32 *index, NvU32 n) {
    NV2080_CTRL_BUS_GET_INFO_V2_PARAMS p = {.busInfoListSize = n};

    for (NvU32 i = 0; i < n; i++) {
        p.busInfoList[i].index = index[i];
    }

    return mimic(ctrl_call(sub, NV2080_CTRL_CMD_BUS_GET_INFO_V2, &p, sizeof(p)),
                 NV2080_CTRL_CMD_BUS_GET_INFO_V2, sub);
}

/* NV2080_CTRL_CMD_GPU_GET_INFO_V2 with the twelve feature indices libcuda asks. */
static NV_STATUS gpu_info_v2(NvHandle sub) {
    static const NvU32 index[] = {0x11, 0x22, 0x27, 0x2a, 0x37, 0x3b,
                                  0x3c, 0x3d, 0x2d, 0x3a, 0x41, 0x44};
    NV2080_CTRL_GPU_GET_INFO_V2_PARAMS p = {.gpuInfoListSize = NV_ARRAY_ELEMENTS(index)};

    for (NvU32 i = 0; i < NV_ARRAY_ELEMENTS(index); i++) {
        p.gpuInfoList[i].index = index[i];
    }

    return mimic(ctrl_call(sub, NV2080_CTRL_CMD_GPU_GET_INFO_V2, &p, sizeof(p)),
                 NV2080_CTRL_CMD_GPU_GET_INFO_V2, sub);
}

/* The device's memory: HEAP_SIZE in KiB, as libcuda reads it. */
static NV_STATUS heap_size(NvHandle sub, uint64_t *bytes) {
    static const NvU32 index[] = {NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE};
    NvU32 data[1] = {};
    NV_STATUS st = fb_get(sub, index, 1, data);

    if (st == NV_OK && bytes != nullptr) {
        *bytes = (uint64_t)data[0] << 10;
    }

    return st;
}

static NV_STATUS gid_info(NvHandle sub, uint8_t uuid[16]) {
    NV2080_CTRL_GPU_GET_GID_INFO_PARAMS p = {
        .flags = NV2080_GPU_CMD_GPU_GET_GID_FLAGS_FORMAT_BINARY,
        .length = 16,
    };
    NV_STATUS st = ctrl_call(sub, NV2080_CTRL_CMD_GPU_GET_GID_INFO, &p, sizeof(p));

    if (uuid == nullptr) {
        return mimic(st, NV2080_CTRL_CMD_GPU_GET_GID_INFO, sub);
    }

    if (st == NV_OK) {
        memcpy(uuid, p.data, 16);
    }

    return st;
}

NV_STATUS mc__gpu_name(NvHandle sub, char name[64]) {
    NV2080_CTRL_GPU_GET_NAME_STRING_PARAMS p = {.gpuNameStringFlags = 0};
    NV_STATUS st = ctrl_call(sub, NV2080_CTRL_CMD_GPU_GET_NAME_STRING, &p, sizeof(p));

    if (st == NV_OK && name != nullptr) {
        memcpy(name, p.gpuNameString.ascii, 63);
        name[63] = '\0';
    }

    return st;
}

/* GR_GET_INFO over indices 0..62, as libcuda sends it (the captured list
 * is sequential), for SM_VERSION and LITTER_NUM_SM_PER_TPC; then the GPC mask
 * and one TPC mask per GPC, which give the SM count (MULTIPROCESSOR_COUNT). */
static NV_STATUS gr_geometry(NvHandle sub, mc_gpu_slot_t *gpu) {
    NV2080_CTRL_GR_INFO list[63] = {};
    NV2080_CTRL_GR_GET_INFO_PARAMS info = {
        .grInfoListSize = NV_ARRAY_ELEMENTS(list),
        .grInfoList = (NvP64)(uintptr_t)list,
    };
    NV2080_CTRL_GR_GET_GPC_MASK_PARAMS gpc = {};
    NV_STATUS st;

    for (NvU32 i = 0; i < NV_ARRAY_ELEMENTS(list); i++) {
        list[i].index = i;
    }

    st = ctrl_call(sub, NV2080_CTRL_CMD_GR_GET_INFO, &info, sizeof(info));
    if (st != NV_OK) {
        return st;
    }

    gpu->info.sm_version = list[NV2080_CTRL_GR_INFO_INDEX_SM_VERSION].data;
    gpu->info.sm_per_tpc = list[NV2080_CTRL_GR_INFO_INDEX_LITTER_NUM_SM_PER_TPC].data;

    st = ctrl_call(sub, NV2080_CTRL_CMD_GR_GET_GPC_MASK, &gpc, sizeof(gpc));
    if (st != NV_OK) {
        return st;
    }

    for (NvU32 g = 0; g < 32; g++) {
        NV2080_CTRL_GR_GET_TPC_MASK_PARAMS tpc = {.gpcId = g};

        if ((gpc.gpcMask & (1u << g)) == 0) {
            continue;
        }

        st = ctrl_call(sub, NV2080_CTRL_CMD_GR_GET_TPC_MASK, &tpc, sizeof(tpc));
        if (st != NV_OK) {
            return st;
        }

        gpu->info.tpc_count += (uint32_t)__builtin_popcount(tpc.tpcMask);
    }

    return NV_OK;
}

/* The device-side FERMI VA spaces: the first is externally owned and UVM's. */
static NV_STATUS fermi_vaspaces(NvHandle device, mc_gpu_slot_t *gpu) {
    NV_VASPACE_ALLOCATION_PARAMETERS ext = {
        .flags = NV_VASPACE_ALLOCATION_FLAGS_IS_EXTERNALLY_OWNED |
                 NV_VASPACE_ALLOCATION_FLAGS_ENABLE_PAGE_FAULTING,
        .vaBase = 0x1000,
        .vaSize = 0x1fffffffff000ULL,
    };
    NV_VASPACE_ALLOCATION_PARAMETERS own = {
        .vaBase = 0x5000000,
        .vaSize = 0x1fffffb000000ULL,
    };
    NV_STATUS st;

    gpu->h_vaspace = mc__gpu_take_handle();
    st = mc__gpu_alloc_as(device, FERMI_VASPACE_A, &ext, gpu->h_vaspace);
    if (st != NV_OK) {
        return st;
    }

    gpu->h_vaspace_own = mc__gpu_take_handle();
    return mc__gpu_alloc_as(device, FERMI_VASPACE_A, &own, gpu->h_vaspace_own);
}

/* measured: A2 615.71.09; varies with the GPU's VA width.
 * libcuda's reservation of the managed VA space's first 4 GiB, from its
 * base: 0xfb000000 bytes at 0x5000000 (cuInit/first, NV50_MEMORY_VIRTUAL).
 * These are the fields libcuda passes; RM fills in the rest (2 MiB pages,
 * contiguous).  libcuda's owner word is its own tag; libmc's is the client,
 * as its other allocations. */
static NV_STATUS reserve_low_va(mc_gpu_slot_t *gpu) {
    NV_MEMORY_ALLOCATION_PARAMS mp = {
        .owner = mc__drv.client,
        .type = NVOS32_TYPE_IMAGE,
        .flags = NVOS32_ALLOC_FLAGS_IGNORE_BANK_PLACEMENT |
                 NVOS32_ALLOC_FLAGS_FORCE_MEM_GROWS_DOWN |
                 NVOS32_ALLOC_FLAGS_FIXED_ADDRESS_ALLOCATE | NVOS32_ALLOC_FLAGS_LAZY |
                 NVOS32_ALLOC_FLAGS_MEMORY_HANDLE_PROVIDED | NVOS32_ALLOC_FLAGS_MAP_NOT_REQUIRED |
                 NVOS32_ALLOC_FLAGS_VIRTUAL,
        .size = 0xfb000000,
        .offset = 0x5000000,
        .hVASpace = gpu->h_vaspace_own,
    };

    return mc__gpu_alloc_as(gpu->h_device, NV50_MEMORY_VIRTUAL, &mp, mc__gpu_take_handle());
}

/* /dev/nvidia<minor>, opened once per GPU and registered with the client. */
static int open_device_node(uint32_t minor) {
    char path[MC_DEV_PATH_MAX];

    snprintf(path, sizeof(path), MC_DEVICE_DEV_PATH_FMT, (int)minor);
    return open(path, O_RDWR | O_CLOEXEC);
}

static void device_path(uint32_t minor, char path[MC_DEV_PATH_MAX]) {
    snprintf(path, MC_DEV_PATH_MAX, MC_DEVICE_DEV_PATH_FMT, (int)minor);
}

/* GET_ATTACHED_IDS, then GET_ID_INFO for each attached id in order, up to and
 * including `self`: captured on two GPUs, the first (at index 1 of the list)
 * gets two calls and the second (at index 0) gets one, with RM returning the
 * same list both times. */
static NV_STATUS attached_each(uint32_t self) {
    NV0000_CTRL_GPU_GET_ATTACHED_IDS_PARAMS attached = {};
    NV_STATUS st = ctrl_call(mc__drv.client, NV0000_CTRL_CMD_GPU_GET_ATTACHED_IDS, &attached,
                             sizeof(attached));

    for (NvU32 i = 0; st == NV_OK && i < NV0000_CTRL_GPU_MAX_ATTACHED_GPUS; i++) {
        NV0000_CTRL_GPU_GET_ID_INFO_PARAMS id_v1 = {};

        if (attached.gpuIds[i] == NV0000_CTRL_GPU_INVALID_ID) {
            break;
        }

        id_v1.gpuId = attached.gpuIds[i];
        st = ctrl_call(mc__drv.client, NV0000_CTRL_CMD_GPU_GET_ID_INFO, &id_v1, sizeof(id_v1));
        if (attached.gpuIds[i] == self) {
            break;
        }
    }

    return mimic(st, NV0000_CTRL_CMD_GPU_GET_ATTACHED_IDS, mc__drv.client);
}

/* measured: A2 615.71.09; varies with the board and libcuda's release;
 * these queries are mimicry, so a board that refuses an index warns and init
 * goes on.  The index lists libcuda sends with BUS_GET_INFO_V2 and FB_GET_INFO_V2, in the
 * order its per-GPU stages send them. */
static const NvU32 bus_first[] = {0x0, 0x2, 0xb};
static const NvU32 bus_pci[] = {0xf, 0x10, 0x2c, 0x2d, 0x3, 0x6};
static const NvU32 fb_after_virt[] = {0x16, 0x9, 0x10};
static const NvU32 fb_after_ecc[] = {0xb, 0x19, 0x1b, 0x18, 0xd, 0x17, 0x8};
static const NvU32 fb_after_gr[] = {0x1a, 0x22, 0x23};
static const NvU32 fb_second[] = {0x3b};

/* Open /dev/nvidia<minor> into fds[k] and register it with the control fd, as
 * one of libcuda's REGISTER_FD rounds does. */
static NV_STATUS open_registered(mc_gpu_slot_t *gpu, int k) {
    gpu->fds[k] = open_device_node(gpu->info.minor);
    if (gpu->fds[k] < 0) {
        return NV_ERR_OPERATING_SYSTEM;
    }

    return mc__rm_register_client_fd(mc__drv.ctl_fd, gpu->fds[k]);
}

/* The GPU's identity on the first fd, the device object and its host queries,
 * then the second round of identity calls on a second fd. */
static NV_STATUS gpu_device(mc_gpu_slot_t *gpu, NvU32 gpu_id) {
    NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS ids = {.gpuId = gpu_id};
    NV0000_CTRL_GPU_GET_ID_INFO_PARAMS id_v1 = {.gpuId = gpu_id};
    NV0080_ALLOC_PARAMETERS dev_ap = {};
    NvHandle h_dev;
    NV_STATUS st;

    st = ctrl_call(mc__drv.client, NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, &ids, sizeof(ids));
    if (st != NV_OK) {
        return st;
    }

    gpu->info.gpu_id = gpu_id;
    gpu->info.minor = ids.deviceInstance;
    gpu->fds[0] = open_device_node(gpu->info.minor);
    if (gpu->fds[0] < 0) {
        return NV_ERR_OPERATING_SYSTEM;
    }

    /* libcuda frees the handle its device is about to take, first.  The status
     * is not checked: a handle with no object yet is what it is meant to see. */
    h_dev = mc__gpu_take_handle();
    mc__rm_free_handle(mc__drv.ctl_fd, mc__drv.client, mc__drv.client, h_dev, "device (pre-alloc)");
    gpu->h_device = h_dev;

    st = attached_each(gpu_id);
    STEP(mc__rm_register_client_fd(mc__drv.ctl_fd, gpu->fds[0]));
    mc__rm_numa_info(gpu->fds[0]);
    STEP(mimic(ctrl_call(mc__drv.client, NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, &ids, sizeof(ids)),
               NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, mc__drv.client));

    dev_ap.deviceId = gpu->info.minor;
    STEP(mc__gpu_alloc_as(mc__drv.client, NV01_DEVICE_0, &dev_ap, h_dev));
    STEP(ISSUE_CTRLS(h_dev, dev_host_ctrls));

    STEP(mimic(ctrl_call(mc__drv.client, NV0000_CTRL_CMD_GPU_GET_ID_INFO, &id_v1, sizeof(id_v1)),
               NV0000_CTRL_CMD_GPU_GET_ID_INFO, mc__drv.client));
    STEP(attached_each(gpu_id));
    STEP(open_registered(gpu, 1));
    return st;
}

/* NV2080_CTRL_CMD_MC_GET_ARCH_INFO, where libcuda makes it, kept to pick the
 * GPU's backend for its shader windows.  A GPU no backend knows is not an
 * error here; its contexts fail in mc__detect_arch. */
static NV_STATUS arch_info(mc_gpu_slot_t *gpu) {
    NvU32 architecture = 0;
    NvU32 implementation = 0;
    NvU32 revision = 0;
    NV_STATUS st = mc__rm_get_arch_info(mc__drv.ctl_fd, mc__drv.client, gpu->h_subdevice,
                                        &architecture, &implementation, &revision);

    if (st == NV_OK) {
        gpu->arch = mc__arch_resolve(architecture, implementation);
    }

    return st;
}

/* The subdevice, then the FB, bus and GPU queries libcuda makes on it, with the
 * device's virtualization query and the client's memop query. */
static NV_STATUS gpu_subdevice(mc_gpu_slot_t *gpu) {
    NV2080_ALLOC_PARAMETERS sub_ap = {};
    NvHandle h_dev = gpu->h_device;
    NvHandle h_sub = mc__gpu_take_handle();
    NV_STATUS st;

    sub_ap.subDeviceId = 0;
    gpu->h_subdevice = h_sub;
    st = mc__gpu_alloc_as(h_dev, NV20_SUBDEVICE_0, &sub_ap, h_sub);
    /* NV2081_BINAPI, libcuda's next object, is not made; its number is taken. */
    mc__gpu_take_handle();

    STEP(heap_size(h_sub, &gpu->info.total_mem));
    STEP(fb_get(h_sub, fb_second, NV_ARRAY_ELEMENTS(fb_second), nullptr));
    STEP(gid_info(h_sub, gpu->info.uuid));
    STEP(ISSUE_CTRLS(h_dev, dev_virt_ctrls));
    STEP(fb_get(h_sub, fb_after_virt, NV_ARRAY_ELEMENTS(fb_after_virt), nullptr));
    STEP(arch_info(gpu));
    STEP(bus_get(h_sub, bus_first, NV_ARRAY_ELEMENTS(bus_first)));
    STEP(ISSUE_CTRLS(h_sub, sub_pci_ctrls));
    STEP(bus_get(h_sub, bus_pci, NV_ARRAY_ELEMENTS(bus_pci)));
    STEP(ISSUE_CTRLS(h_sub, sub_pci_bar_ctrls));
    STEP(fb_get(h_sub, fb_after_ecc, NV_ARRAY_ELEMENTS(fb_after_ecc), nullptr));
    STEP(ISSUE_CTRLS(h_sub, sub_engine_ctrls));
    STEP(ISSUE_CTRLS(mc__drv.client, client_memop_ctrls));
    STEP(gpu_info_v2(h_sub));
    return st;
}

/* The OS event on the third REGISTER_FD round's fd, then the geometry and the
 * capability tables, and the FB caps that libcuda reads after them. */
static NV_STATUS gpu_caps(mc_gpu_slot_t *gpu) {
    NvHandle h_dev = gpu->h_device;
    NvHandle h_sub = gpu->h_subdevice;
    NV_STATUS st = open_registered(gpu, 2);

    STEP(mc__rm_alloc_os_event(gpu->fds[2], mc__drv.client, h_dev));
    STEP(gr_geometry(h_sub, gpu));
    STEP(ISSUE_CTRLS(h_sub, sub_caps_head_ctrls));
    STEP(ce_engines(h_sub));
    STEP(ISSUE_CTRLS(h_sub, sub_caps_tail_ctrls));
    STEP(ISSUE_CTRLS(h_dev, dev_fb_caps_ctrls));
    STEP(fb_get(h_sub, fb_after_gr, NV_ARRAY_ELEMENTS(fb_after_gr), nullptr));
    return st;
}

/* The usermode window, the subdevice master and the shared data, each mapped or
 * allocated as libcuda does, then the GSP features.  The mappings last as long
 * as the process. */
static NV_STATUS gpu_usermode(mc_gpu_slot_t *gpu) {
    NvHandle h_sub = gpu->h_subdevice;
    NvHandle h_um = mc__gpu_take_handle();
    NvHandle h_master;
    NvHandle h_shared;
    /* The class has no parameter struct; libcuda still passes a pointer. */
    NvU64 none[2] = {};
    char path[MC_DEV_PATH_MAX];
    /* libcuda maps the shared data too; libmc keeps no pointer to it. */
    void *map = nullptr;
    NV_STATUS st;

    device_path(gpu->info.minor, path);
    /* Not the architecture's own class: libcuda takes TURING_USERMODE_A
     * (measured on an A2), and RM's class list offers it on every Turing,
     * Ampere but GA10B, Ada, Hopper, Blackwell and GR10x chip, so no backend
     * has to name it. */
    st = mc__gpu_alloc_as(h_sub, TURING_USERMODE_A, nullptr, h_um);
    gpu->h_usermode = h_um;
    STEP(addr_space_type(h_um, 0x80002));
    STEP(mc__rm_map_memory(mc__drv.ctl_fd, path, mc__drv.client, h_sub, h_um, 0, 0x10000, 0x3080002,
                           &gpu->usermode_cpu));

    h_master = mc__gpu_take_handle();
    STEP(mc__gpu_alloc_as(h_sub, GF100_SUBDEVICE_MASTER, nullptr, h_master));
    STEP(ISSUE_CTRLS(h_master, master_ctrls));

    /* The mapping covers the release's NV00DE_SHARED_DATA, as libcuda's does:
     * its 0xc70 bytes on 615.71.09 (A2) are that release's sizeof, which is
     * 0xc48 or 0xc50 on other verified releases. */
    h_shared = mc__gpu_take_handle();
    STEP(mc__gpu_alloc_as(h_sub, RM_USER_SHARED_DATA, none, h_shared));
    STEP(addr_space_type(h_shared, 0x80001));
    STEP(mc__rm_map_memory(mc__drv.ctl_fd, "/dev/nvidiactl", mc__drv.client, h_sub, h_shared, 0,
                           sizeof(NV00DE_SHARED_DATA), 0x3088001, &map));
    STEP(ISSUE_CTRLS(h_sub, sub_gsp_ctrls));
    return st;
}

/* The device's FERMI VA spaces, then the GPU's names and mode rules, last. */
static NV_STATUS gpu_vaspaces_and_names(mc_gpu_slot_t *gpu) {
    NV_STATUS st = fermi_vaspaces(gpu->h_device, gpu);

    STEP(ISSUE_CTRLS(gpu->h_subdevice, sub_name_ctrls));
    STEP(mc__gpu_name(gpu->h_subdevice, gpu->info.name));
    STEP(gid_info(gpu->h_subdevice, nullptr));
    STEP(ISSUE_CTRLS(gpu->h_subdevice, sub_mode_rules_ctrls));
    return st;
}

/* One GPU's objects and identity, in libcuda's order (cuInit/first): each stage
 * runs once the one before it has succeeded. */
static NV_STATUS gpu_objects(mc_gpu_slot_t *gpu, NvU32 gpu_id) {
    NV_STATUS st = gpu_device(gpu, gpu_id);

    if (st == NV_OK) {
        st = gpu_subdevice(gpu);
    }

    if (st == NV_OK) {
        st = gpu_caps(gpu);
    }

    if (st == NV_OK) {
        st = gpu_usermode(gpu);
    }

    if (st == NV_OK) {
        st = gpu_vaspaces_and_names(gpu);
    }

    return st;
}

/* The shader windows' reservation, made where libcuda's cuInit makes it, after
 * the per-GPU blocks: PROT_NONE CPU VA, so no UVM allocation (CPU VA = GPU VA)
 * lands on a window.  One for the process, as large and as aligned as the
 * largest GPU layout asks; each GPU's windows sit at its own offsets in it.
 * libcuda's mapping is exactly that size and was aligned in every capture;
 * this one asks for the alignment more and trims the excess, so the
 * alignment never rests on where the kernel puts it. */
static NV_STATUS reserve_windows(int n) {
    NvU64 bytes = 0;
    NvU64 align = 0;
    uintptr_t raw;
    uintptr_t base;
    void *got;

    for (int i = 0; i < n; i++) {
        const mc_arch_desc_t *arch = mc__drv.gpus[i].arch;

        if (arch != nullptr) {
            bytes = arch->lay.windows_bytes > bytes ? arch->lay.windows_bytes : bytes;
            align = arch->lay.windows_align > align ? arch->lay.windows_align : align;
        }
    }

    if (bytes == 0) {
        return NV_OK;
    }

    got = mmap(nullptr, bytes + align, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (got == MAP_FAILED) {
        MC_ERROR_LOG("shader windows: mmap(%#llx): %s", (unsigned long long)(bytes + align),
                     strerror(errno));
        return NV_ERR_NO_MEMORY;
    }

    raw = (uintptr_t)got;
    base = (raw + align - 1) & ~(uintptr_t)(align - 1);
    if (base > raw) {
        munmap(got, base - raw);
    }

    if (raw + align > base) {
        munmap((void *)(base + bytes), raw + align - base);
    }

    mc__drv.windows = (void *)base;
    mc__drv.windows_bytes = bytes;
    for (int i = 0; i < n; i++) {
        mc_gpu_slot_t *gpu = &mc__drv.gpus[i];

        if (gpu->arch != nullptr) {
            NvU64 smem_align = gpu->arch->lay.smem_window_align;

            gpu->lmem_window = base + gpu->arch->lay.lmem_window_offset;
            gpu->smem_window =
                (base + gpu->arch->lay.smem_window_offset + smem_align - 1) & ~(smem_align - 1);
        }
    }

    return NV_OK;
}

/* Probe index of every GPU in CUDA ordinal order, then the hidden ones.  The
 * PCI key packs domain, bus and slot, so the ordering needs no other call. */
static NV_STATUS assign_ordinals(int n) {
    uint64_t keys[MC_MAX_DEVICES];
    uint8_t uuids[MC_MAX_DEVICES][16];
    int visible;
    bool taken[MC_MAX_DEVICES] = {};
    int order[MC_MAX_DEVICES];
    int k = 0;

    for (int i = 0; i < n; i++) {
        const nv_ioctl_card_info_t *card = card_for_minor(mc__drv.gpus[i].info.minor);

        if (card == nullptr) {
            MC_ERROR_LOG("no CARD_INFO entry for /dev/nvidia%u", mc__drv.gpus[i].info.minor);
            return NV_ERR_OBJECT_NOT_FOUND;
        }

        mc__drv.gpus[i].info.pci_domain = card->pci_info.domain;
        mc__drv.gpus[i].info.pci_bus = card->pci_info.bus;
        mc__drv.gpus[i].info.pci_device = card->pci_info.slot;
        mc__drv.gpus[i].info.pci_function = card->pci_info.function;
        keys[i] = ((uint64_t)card->pci_info.domain << 32) | ((uint64_t)card->pci_info.bus << 16) |
                  ((uint64_t)card->pci_info.slot << 8) | card->pci_info.function;
        memcpy(uuids[i], mc__drv.gpus[i].info.uuid, sizeof(uuids[i]));
    }

    /* libcuda's cuInit fails a list that names a GPU twice (101) or leaves
     * none (100). */
    visible =
        mc__device_ordinals(keys, uuids, n, getenv("CUDA_VISIBLE_DEVICES"), mc__drv.ord_to_probe);
    if (visible <= 0) {
        MC_ERROR_LOG("CUDA_VISIBLE_DEVICES %s",
                     visible < 0 ? "names a GPU twice" : "leaves no GPU");
        return NV_ERR_INVALID_DEVICE;
    }

    mc__drv.ordinals = visible;
    for (int i = 0; i < visible; i++) {
        taken[mc__drv.ord_to_probe[i]] = true;
        order[k++] = mc__drv.ord_to_probe[i];
    }

    for (int i = 0; i < n; i++) {
        if (!taken[i]) {
            order[k++] = i;
        }
    }

    memcpy(mc__drv.ord_to_probe, order, sizeof(int) * (size_t)n);
    return NV_OK;
}

/* The root's fabric status, the first control of the tail. */
static const ctrl_t root_fabric_ctrls[] = {
    CTRL(NV0000_CTRL_CMD_SYSTEM_GET_FABRIC_STATUS, NV0000_CTRL_SYSTEM_GET_FABRIC_STATUS_PARAMS),
};

static const ctrl_t sub_rc_ctrls[] = {
    CTRL0(NV2080_CTRL_CMD_RC_RELEASE_WATCHDOG_REQUESTS),
    CTRL0(NV2080_CTRL_CMD_RC_SOFT_DISABLE_WATCHDOG),
};

/* SYSTEM_GET_P2P_CAPS_MATRIX over every probed GPU as group A (captured with
 * two GPUs: grpACount = the probed count, gpuIdGrpA = the probed gpuIds,
 * grpBCount 0).  A group holds at most NV0000_CTRL_SYSTEM_MAX_P2P_GROUP_GPUS
 * (8) ids; how libcuda asks about more GPUs is not measured, so past 8 only
 * the first 8 are asked about, rather than writing past the array. */
static NV_STATUS p2p_caps_matrix(int n) {
    if (n > (int)NV0000_CTRL_SYSTEM_MAX_P2P_GROUP_GPUS) {
        n = (int)NV0000_CTRL_SYSTEM_MAX_P2P_GROUP_GPUS;
    }

    NV0000_CTRL_SYSTEM_GET_P2P_CAPS_MATRIX_PARAMS p = {.grpACount = (NvU32)n};

    for (int i = 0; i < n; i++) {
        p.gpuIdGrpA[i] = mc__drv.gpus[i].info.gpu_id;
    }

    return mimic(
        ctrl_call(mc__drv.client, NV0000_CTRL_CMD_SYSTEM_GET_P2P_CAPS_MATRIX, &p, sizeof(p)),
        NV0000_CTRL_CMD_SYSTEM_GET_P2P_CAPS_MATRIX, mc__drv.client);
}

static const ctrl_t sub_link_ctrls[] = {
    CTRL(NV2080_CTRL_CMD_BUS_GET_C2C_INFO, NV2080_CTRL_CMD_BUS_GET_C2C_INFO_PARAMS),
    CTRL(NV2080_CTRL_CMD_NVLINK_GET_NVLINK_STATUS, NV2080_CTRL_CMD_NVLINK_GET_NVLINK_STATUS_PARAMS),
};

/* The GPU's NV50_THIRD_PARTY_P2P, bound to its externally owned VA space, that
 * device blocks are registered with for GPUDirect RDMA.  libcuda asks for BAR1
 * (measured on the A2).  RM refuses BAR1 on a GPU with a coherent CPU mapping
 * and wants NVLINK there (third_party_p2p.c), which libcuda was not measured
 * on.  Optional: without it h_p2p stays 0 and blocks are not registered. */
static void p2p_object(mc_gpu_slot_t *gpu) {
    NV503C_ALLOC_PARAMETERS p2p = {
        .flags = DRF_DEF(503C, _ALLOC_PARAMETERS_FLAGS, _TYPE, _BAR1),
    };
    NV503C_CTRL_REGISTER_VA_SPACE_PARAMS reg = {.hVASpace = gpu->h_vaspace};
    NvHandle h = mc__gpu_take_handle();
    NV_STATUS st = mc__gpu_alloc_as(gpu->h_subdevice, NV50_THIRD_PARTY_P2P, &p2p, h);

    if (st != NV_OK) {
        p2p.flags = DRF_DEF(503C, _ALLOC_PARAMETERS_FLAGS, _TYPE, _NVLINK);
        st = mc__gpu_alloc_as(gpu->h_subdevice, NV50_THIRD_PARTY_P2P, &p2p, h);
    }

    if (st != NV_OK) {
        MC_DEBUG_LOG("no third-party P2P object on gpuId 0x%x; blocks stay unregistered",
                     gpu->info.gpu_id);
        return;
    }

    if (ctrl_call(h, NV503C_CTRL_CMD_REGISTER_VA_SPACE, &reg, sizeof(reg)) != NV_OK) {
        mc__rm_free_handle(mc__drv.ctl_fd, mc__drv.client, gpu->h_subdevice, h, "h_p2p");
        return;
    }

    gpu->h_p2p = h;
    gpu->p2p_token = reg.vaSpaceToken;
}

/* The root's fabric status, then the RC controls on each subdevice. */
static NV_STATUS root_and_rc(int n) {
    NV_STATUS st = ISSUE_CTRLS(mc__drv.client, root_fabric_ctrls);

    for (int i = 0; st == NV_OK && i < n; i++) {
        st = ISSUE_ACTIONS(mc__drv.gpus[i].h_subdevice, sub_rc_ctrls);
    }

    return st;
}

/* measured: A2 615.71.09; varies with the GPU count; with more than two
 * GPUs which pairs libcuda asks about is not measured.
 * The peer atomics query libcuda makes once, from the first GPU's subdevice,
 * about the second GPU (measured for two GPUs: capType 2, the second gpuId).
 * It answers NOT_SUPPORTED on this pair and libcuda goes on, so its status is
 * dropped. */
static void peer_atomics_query(int n) {
    if (n < 2) {
        return;
    }

    NV2080_CTRL_CMD_BUS_GET_PCIE_SUPPORTED_GPU_ATOMICS_PARAMS atomics = {
        .capType = 2,
        .dbdf = mc__drv.gpus[1].info.gpu_id,
    };

    (void)ctrl_call(mc__drv.gpus[0].h_subdevice, NV2080_CTRL_CMD_BUS_GET_PCIE_SUPPORTED_GPU_ATOMICS,
                    &atomics, sizeof(atomics));
}

/* The link controls of each GPU's subdevice: C2C and NVLink status. */
static NV_STATUS link_ctrls(int n) {
    NV_STATUS st = NV_OK;

    for (int i = 0; st == NV_OK && i < n; i++) {
        st = ISSUE_CTRLS(mc__drv.gpus[i].h_subdevice, sub_link_ctrls);
    }

    return st;
}

/* UVM registers the visible GPUs only, in ordinal order. */
static NV_STATUS uvm_register_visible(void) {
    NV_STATUS st = NV_OK;

    for (int k = 0; st == NV_OK && k < mc__drv.ordinals; k++) {
        mc_gpu_slot_t *gpu = &mc__drv.gpus[mc__drv.ord_to_probe[k]];
        /* libcuda makes this query for each GPU too.  libmc does not read the
         * answer, so it goes to a local. */
        bool pageable = false;

        st = mc__uvm_register_gpu_uuid(mc__drv.uvm_fd, gpu->info.uuid, gpu->inst_uuid);
        if (st == NV_OK && mc__uvm_pageable_mem_access_on_gpu(mc__drv.uvm_fd, gpu->inst_uuid,
                                                              &pageable) != NV_OK) {
            MC_WARN_LOG("cuInit: UVM pageable-access query refused; its answer is not used, "
                        "continuing");
        }
    }

    return st;
}

/* The low 0xfb000000 bytes of each probed GPU's managed VA space, in probe order. */
static NV_STATUS reserve_low_va_all(int n) {
    NV_STATUS st = NV_OK;

    for (int k = 0; st == NV_OK && k < n; k++) {
        st = reserve_low_va(&mc__drv.gpus[mc__drv.ord_to_probe[k]]);
    }

    return st;
}

/* Every probed GPU's P2P object, in probe order. */
static void p2p_objects(int n) {
    for (int k = 0; k < n; k++) {
        p2p_object(&mc__drv.gpus[mc__drv.ord_to_probe[k]]);
    }
}

/* The tail of cuInit, after both GPU blocks, in the order libcuda makes it
 * (libcuda-research reverse/parity/cards/init/cuInit.md, "Tail, after both GPU
 * blocks").  The peer atomics query sits after the P2P caps matrix and before
 * the link controls, as the measured trace has it.  `n` GPUs were probed; the
 * visible ones are first in `ord_to_probe`. */
static NV_STATUS tail(int n) {
    NV_STATUS st = root_and_rc(n);

    if (st == NV_OK) {
        st = p2p_caps_matrix(n);
    }

    if (st == NV_OK) {
        peer_atomics_query(n);
        st = link_ctrls(n);
    }

    if (st == NV_OK) {
        st = uvm_register_visible();
    }

    if (st == NV_OK) {
        st = reserve_low_va_all(n);
    }

    if (st == NV_OK) {
        p2p_objects(n);
    }

    return st;
}

/* Undo a failed mc_driver_init.  Freeing the client releases every RM object
 * under it, but not the fds: those are closed here, and the GPU table is zeroed.
 * Kept for the next attempt: next_handle (handle numbers keep rising), and the
 * card table, ordinals and uvm_pageable, which that attempt overwrites before
 * anything reads them. */
static void teardown(void) {
    if (mc__drv.client != 0) {
        mc__rm_free_handle(mc__drv.ctl_fd, mc__drv.client, mc__drv.client, mc__drv.client,
                           "client");
    }

    for (int i = 0; i < MC_MAX_DEVICES; i++) {
        for (int k = 0; k < 3; k++) {
            if (mc__drv.gpus[i].fds[k] >= 0) {
                close(mc__drv.gpus[i].fds[k]);
            }
        }
    }

    if (mc__drv.uvm_mm_fd >= 0) {
        close(mc__drv.uvm_mm_fd);
    }

    if (mc__drv.uvm_fd >= 0) {
        close(mc__drv.uvm_fd);
    }

    if (mc__drv.ctl_fd >= 0) {
        close(mc__drv.ctl_fd);
    }

    if (mc__drv.windows != nullptr) {
        munmap(mc__drv.windows, mc__drv.windows_bytes);
        mc__drv.windows = nullptr;
    }

    if (mc__drv.va_pool_held) {
        mc__va_pool_fini();
        mc__drv.va_pool_held = false;
    }

    memset(&mc__drv.gpus, 0, sizeof(mc__drv.gpus));
    mc__drv.client = 0;
    mc__drv.ctl_fd = mc__drv.uvm_fd = mc__drv.uvm_mm_fd = -1;
}

/* The VA pool, sized by the visible GPUs as libcuda sizes its reservation
 * (MC_VA_POOL_BYTES), held for the process: the contexts use it and none releases it. */
static NV_STATUS va_pool_up(void) {
    if (mc__va_pool_init(MC_VA_POOL_BYTES(mc__drv.ordinals)) != 0) {
        return NV_ERR_NO_MEMORY;
    }

    mc__drv.va_pool_held = true;
    return NV_OK;
}

static NV_STATUS driver_init_locked(void) {
    NvHandle cc = 0;
    NvU32 ids[MC_MAX_DEVICES];
    int n = 0;
    NV_STATUS st;

    mc__drv.ctl_fd = open(MC_CONTROL_DEV_PATH, O_RDWR | O_CLOEXEC);
    if (mc__drv.ctl_fd < 0) {
        MC_ERROR_LOG("open %s: %s", MC_CONTROL_DEV_PATH, strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    /* teardown closes every slot's fds, so unused slots must read -1, not 0. */
    for (int i = 0; i < MC_MAX_DEVICES; i++) {
        mc__drv.gpus[i].fds[0] = mc__drv.gpus[i].fds[1] = mc__drv.gpus[i].fds[2] = -1;
    }

    st = process_objects(&cc);
    if (st == NV_OK) {
        st = uvm_up();
    }

    if (st == NV_OK) {
        st = probe_and_attach(cc, ids, &n);
    }

    for (int i = 0; st == NV_OK && i < n; i++) {
        st = gpu_objects(&mc__drv.gpus[i], ids[i]);
    }

    if (st == NV_OK) {
        st = reserve_windows(n);
    }

    if (st == NV_OK) {
        st = assign_ordinals(n);
    }

    if (st == NV_OK) {
        st = va_pool_up();
    }

    if (st == NV_OK) {
        st = tail(n);
    }

    return st;
}

/* ---- Accessors the device queries and contexts read ---------------------- */

static mc_status_t query_status(void) {
    return mc__drv.ready ? MC_EINVAL : MC_ENOTREADY;
}

mc_status_t mc__gpu_status(NV_STATUS st) {
    if (st == NV_OK) {
        return MC_OK;
    }

    if (st == NV_ERR_INVALID_DEVICE) {
        return MC_EINVAL; /* assign_ordinals: CUDA_VISIBLE_DEVICES is unusable */
    }

    return st == NV_ERR_LIB_RM_VERSION_MISMATCH ? MC_EVERSION : MC_EIOCTL;
}

void mc__state_lock(void) {
    pthread_mutex_lock(&mc__drv.lock);
}

void mc__state_unlock(void) {
    pthread_mutex_unlock(&mc__drv.lock);
}

mc_status_t mc__gpu_count(int *count) {
    if (!mc__drv.ready) {
        return MC_ENOTREADY;
    }

    *count = mc__drv.ordinals;
    return MC_OK;
}

mc_status_t mc__gpu_lookup(int ordinal, mc_gpu_t *out) {
    mc_gpu_slot_t *gpu = mc__gpu_at(ordinal);

    if (gpu == nullptr) {
        return query_status();
    }

    *out = mc__gpu_view_of(gpu);
    return MC_OK;
}

mc_status_t mc_driver_init(unsigned flags) {
    mc_status_t out = MC_OK;

    if (flags != 0) {
        return MC_EINVAL;
    }

    pthread_mutex_lock(&mc__drv.lock);
    if (!mc__drv.ready) {
        NV_STATUS st = driver_init_locked();

        out = mc__gpu_status(st);
        if (st != NV_OK) {
            teardown();
        } else {
            mc__drv.ready = true;
            mc__process_ready();
        }
    }

    pthread_mutex_unlock(&mc__drv.lock);
    return out;
}
