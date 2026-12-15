/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/rm_info.c — device and OS queries that read RM's state without
 * changing it: the card table and the system parameters, NUMA and OS-event
 * setup, the FB heap and memory accounting, the class list and architecture id,
 * the GPU id, object export and import between fds, and handle-duplicate
 * checks.
 */

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

/* Driver-release configuration (tools/nvidia_conftest.sh, force-included by
 * the build).  Without it every MC_NV_HAVE_* test would read as 0. */
#ifndef MC_NV_HAVE_CHANNEL_HANDLE_VASPACE
#error "libmc must be compiled with the generated mc_nv_config.h (see cmake/LibmcNvidia.cmake)"
#endif

#include "base/log.h"
#include "driver/devnode.h"
#include "driver/rm.h"

#include <alloc/alloc_channel.h> /* NV_CHANNEL_ALLOC_PARAMS */
#include <class/cl0000.h>        /* NV01_ROOT */
#include <class/cl003e.h>        /* NV01_MEMORY_SYSTEM */
#include <class/cl0040.h>        /* NV01_MEMORY_LOCAL_USER */
#include <class/cl0071.h>        /* NV01_MEMORY_SYSTEM_OS_DESCRIPTOR */
#include <class/cl503c.h>        /* NV50_THIRD_PARTY_P2P */
#include <class/cl50a0.h>        /* NV50_MEMORY_VIRTUAL */
#include <class/cl90f1.h>        /* FERMI_VASPACE_A */
#include <class/cla06c.h>        /* KEPLER_CHANNEL_GROUP_A */
#include <class/clb0b5sw.h>      /* NVB0B5_ALLOCATION_PARAMETERS */
#include <class/clc661.h>        /* HOPPER_USERMODE_A */
#include <class/clc86f.h>        /* HOPPER_CHANNEL_GPFIFO_A */
#include <class/clc8b5.h>        /* HOPPER_DMA_COPY_A */
#include <class/clcbc0.h>        /* HOPPER_COMPUTE_A */
#include <ctrl/ctrl0000/ctrl0000client.h>
#include <ctrl/ctrl0000/ctrl0000unix.h>
#include <ctrl/ctrl0080/ctrl0080gpu.h> /* GPU_GET_CLASSLIST_V2 */
#include <ctrl/ctrl2080/ctrl2080fb.h>  /* FB_GET_INFO_V2 */
#include <ctrl/ctrl2080/ctrl2080gpu.h>
#include <ctrl/ctrl2080/ctrl2080mc.h>  /* MC_GET_ARCH_INFO */
#include <ctrl/ctrl503c.h>             /* REGISTER_VIDMEM, REGISTER_VA_SPACE */
#include <ctrl/ctrla06f/ctrla06fgpfifo.h>
#include <ctrl/ctrlc36f.h>
#include <nv-ioctl-numa.h> /* NV_ESC_NUMA_INFO, nv_ioctl_numa_info_t */
#include <nv-ioctl-numbers.h>
#include <nv-ioctl.h>
#include <nv-unix-nvos-params-wrappers.h>
#include <nv_escape.h>
#include <nvos.h>

#define MCL_ENABLE_UNSTABLE_API 1
#include <mc/mcl.h> /* mcl_ioctl_status, the one ioctl status helper */

/* libcuda passes room for every possible card (NV_MAX_DEVICES entries,
 * 2304 bytes); the driver refuses a buffer smaller than the card count. */
NV_STATUS mc__rm_card_table(int ctl_fd, nv_ioctl_card_info_t ci[NV_MAX_DEVICES]) {
    long r;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_CARD_INFO, nv_ioctl_card_info_t[NV_MAX_DEVICES]), ci);
    if (r != 0) {
        MC_ERROR_LOG("CARD_INFO: %s", strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    return NV_OK;
}

/* The list is libcuda's, in its order, and the driver owns it: the reclaimable
 * index exists only where this release's headers define it (a probe), so core
 * cannot name it.  RM reports sizes in KiB.  The reclaimable figure counts
 * sysmem page-pool pages, not vidmem, and the tax is a WDDM reservation;
 * libcuda's answer on an A2 used neither, and neither does libmc's.  They are
 * asked so the call is the one libcuda makes. */
NV_STATUS mc__rm_fb_heap(int ctl_fd, NvHandle client, NvHandle subdevice, NvU64 *out_free,
                         NvU64 *out_size) {
    static const NvU32 index[] = {
        NV2080_CTRL_FB_INFO_INDEX_HEAP_FREE,
#if MC_NV_HAVE_FB_INFO_HEAP_RECLAIMABLE
        NV2080_CTRL_FB_INFO_INDEX_HEAP_RECLAIMABLE,
#endif
        NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE,
        NV2080_CTRL_FB_INFO_INDEX_FB_TAX_SIZE_KB,
    };
    NV2080_CTRL_FB_GET_INFO_V2_PARAMS p = {.fbInfoListSize = NV_ARRAY_ELEMENTS(index)};
    NV_STATUS st;

    for (NvU32 i = 0; i < p.fbInfoListSize; i++) {
        p.fbInfoList[i].index = index[i];
    }

    st = mc__rm_control(ctl_fd, client, subdevice, NV2080_CTRL_CMD_FB_GET_INFO_V2, &p, sizeof(p));
    if (st != NV_OK) {
        return st;
    }

    for (NvU32 i = 0; i < p.fbInfoListSize; i++) {
        if (p.fbInfoList[i].index == NV2080_CTRL_FB_INFO_INDEX_HEAP_FREE) {
            *out_free = (NvU64)p.fbInfoList[i].data << 10;
        } else if (p.fbInfoList[i].index == NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE) {
            *out_size = (NvU64)p.fbInfoList[i].data << 10;
        }
    }

    return NV_OK;
}

NV_STATUS mc__rm_memacct_impl(int ctl_fd, NvHandle client, NvU32 *out_impl) {
#if MC_NV_HAVE_MEMACCT_GET_IMPL
    NV0000_CTRL_OS_UNIX_MEMACCT_GET_IMPL_PARAMS p = {};
    NV_STATUS st;

    st = mc__rm_control(ctl_fd, client, client, NV0000_CTRL_OS_UNIX_CMD_MEMACCT_GET_IMPL, &p,
                        sizeof(p));
    if (st == NV_OK) {
        *out_impl = p.impl;
    }

    return st;
#else
    (void)ctl_fd;
    (void)client;
    (void)out_impl;
    return NV_ERR_NOT_SUPPORTED;
#endif
}

/*
 * Identify the chip.  NV2080_CTRL_CMD_MC_GET_ARCH_INFO returns a flat
 * {architecture, implementation, revision, subRevision}, which is a better
 * fit than NV2080_CTRL_CMD_GPU_GET_INFO_V2 -- that one needs an index list
 * built up per field, and this SDK does not even define an ARCHITECTURE
 * index for it.
 *
 * The implementation value is namespaced per architecture (GA100, GH100,
 * AD100, GB100 and GB200 all report 0), so callers must treat the pair as a
 * unit and test the architecture first.
 */
NV_STATUS mc__rm_get_arch_info(int ctl_fd, NvHandle h_client, NvHandle h_subdevice,
                               NvU32 *out_architecture, NvU32 *out_implementation,
                               NvU32 *out_revision) {
    NV2080_CTRL_MC_GET_ARCH_INFO_PARAMS p = {};
    NV_STATUS st;

    st = mc__rm_control(ctl_fd, h_client, h_subdevice, NV2080_CTRL_CMD_MC_GET_ARCH_INFO, &p,
                        sizeof(p));
    if (st != NV_OK) {
        MC_ERROR_LOG("NV2080_CTRL_CMD_MC_GET_ARCH_INFO failed");
        return st;
    }

    if (out_architecture) {
        *out_architecture = p.architecture;
    }

    if (out_implementation) {
        *out_implementation = p.implementation;
    }

    if (out_revision) {
        *out_revision = p.revision;
    }

    return NV_OK;
}

/*
 * Enumerate the classes this device exposes.  Parented on the DEVICE, not
 * the subdevice -- NV0080 controls are device-scoped.
 */
NV_STATUS mc__rm_get_classlist(int ctl_fd, NvHandle h_client, NvHandle h_device, NvU32 *out_classes,
                               NvU32 max_classes, NvU32 *out_count) {
    NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS p = {};
    NvU32 n;
    NV_STATUS st;

    if (out_count) {
        *out_count = 0;
    }

    if (out_classes == nullptr || out_count == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    st = mc__rm_control(ctl_fd, h_client, h_device, NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2, &p,
                        sizeof(p));
    if (st != NV_OK) {
        MC_ERROR_LOG("NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2 failed");
        return st;
    }

    n = p.numClasses;
    /* RM should never exceed its own array bound, but this value crosses a
     * trust boundary and indexes a copy loop, so clamp rather than trust. */
    if (n > NV0080_CTRL_GPU_CLASSLIST_MAX_SIZE) {
        n = NV0080_CTRL_GPU_CLASSLIST_MAX_SIZE;
    }

    if (n > max_classes) {
        n = max_classes;
    }

    memcpy(out_classes, p.classList, (size_t)n * sizeof(NvU32));
    *out_count = n;
    return NV_OK;
}

NV_STATUS mc__rm_gpu_id(int ctl_fd, NvHandle client, NvHandle subdevice, NvU32 *out_gpu_id) {
    NV2080_CTRL_GPU_GET_ID_PARAMS p = {};
    NV_STATUS st;

    st = mc__rm_control(ctl_fd, client, subdevice, NV2080_CTRL_CMD_GPU_GET_ID, &p, sizeof(p));
    if (st == NV_OK) {
        *out_gpu_id = p.gpuId;
    }

    return st;
}

NV_STATUS mc__rm_attach_gpu_to_fd(int fd, NvU32 gpu_id) {
    NvU32 ids[NV_MAX_DEVICES] = {gpu_id};
    long r;

    r = mcl_ioctl(fd, MC_RM_IOWR(NV_ESC_ATTACH_GPUS_TO_FD, NvU32[NV_MAX_DEVICES]), ids);
    if (r != 0) {
        MC_ERROR_LOG("ATTACH_GPUS_TO_FD: %s", strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    return NV_OK;
}

NV_STATUS mc__rm_export_objects(int ctl_fd, NvHandle client, int fd, NvHandle device,
                                NvU16 max_objects, const NvU8 *metadata, const NvHandle *objects,
                                NvU16 n, NvU16 index) {
    NV0000_CTRL_OS_UNIX_EXPORT_OBJECTS_TO_FD_PARAMS p = {
        .fd = fd, .hDevice = device, .maxObjects = max_objects, .numObjects = n, .index = index};

    if (n > NV0000_CTRL_OS_UNIX_EXPORT_OBJECTS_TO_FD_MAX_OBJECTS) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    if (metadata != nullptr) {
        memcpy(p.metadata, metadata, sizeof(p.metadata));
    }

    memcpy(p.objects, objects, n * sizeof(*objects));
    return mc__rm_control(ctl_fd, client, client, NV0000_CTRL_CMD_OS_UNIX_EXPORT_OBJECTS_TO_FD, &p,
                          sizeof(p));
}

NV_STATUS mc__rm_export_object_info(int ctl_fd, NvHandle client, int fd, NvU16 *out_max_objects,
                                    NvU8 *out_metadata) {
    NV0000_CTRL_OS_UNIX_GET_EXPORT_OBJECT_INFO_PARAMS p = {.fd = fd};
    NV_STATUS st;

    st = mc__rm_control(ctl_fd, client, client, NV0000_CTRL_CMD_OS_UNIX_GET_EXPORT_OBJECT_INFO, &p,
                        sizeof(p));
    if (st == NV_OK) {
        *out_max_objects = p.maxObjects;
        memcpy(out_metadata, p.metadata, sizeof(p.metadata));
    }

    return st;
}

NV_STATUS mc__rm_objects_are_duplicates(int ctl_fd, NvHandle client, NvHandle a, NvHandle b) {
    NV0000_CTRL_CLIENT_OBJECTS_ARE_DUPLICATES_PARAMS p = {.hObject1 = a, .hObject2 = b};

    return mc__rm_control(ctl_fd, client, client, NV0000_CTRL_CMD_CLIENT_OBJECTS_ARE_DUPLICATES, &p,
                          sizeof(p));
}

NV_STATUS mc__rm_import_objects(int ctl_fd, NvHandle client, int fd, NvHandle parent, NvU16 index,
                                NvU16 count, NvHandle *out_handles) {
    NV0000_CTRL_OS_UNIX_IMPORT_OBJECTS_FROM_FD_PARAMS p = {
        .fd = fd, .hParent = parent, .numObjects = count, .index = index};
    NV_STATUS st;

    if (count == 0 || count > NV0000_CTRL_OS_UNIX_IMPORT_OBJECTS_TO_FD_MAX_OBJECTS) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    for (NvU16 i = 0; i < count; i++) {
        p.objects[i] = mc__rm_new_handle();
    }

    st = mc__rm_control(ctl_fd, client, client, NV0000_CTRL_CMD_OS_UNIX_IMPORT_OBJECTS_FROM_FD, &p,
                        sizeof(p));
    if (st == NV_OK) {
        memcpy(out_handles, p.objects, count * sizeof(*out_handles));
    }

    return st;
}

/* NV_ESC_NUMA_INFO on the device fd: the NUMA node the system assigned the
 * card.  libcuda asks right after REGISTER_FD and uses neither the answer
 * nor the status: under gVisor the call fails with EINVAL and libcuda goes
 * on (cards/init/cuInit.md). */
void mc__rm_numa_info(int dev_fd) {
    nv_ioctl_numa_info_t info = {};

    (void)mcl_ioctl(dev_fd, MC_RM_IOWR(NV_ESC_NUMA_INFO, nv_ioctl_numa_info_t), &info);
}

/* NV_ESC_ALLOC_OS_EVENT on the device fd, which is also the event's fd: the
 * captured call names the fd it was made on (cards/init/cuInit.md). */
NV_STATUS mc__rm_alloc_os_event(int dev_fd, NvHandle client, NvHandle device) {
    nv_ioctl_alloc_os_event_t ev = {.hClient = client, .hDevice = device, .fd = (NvU32)dev_fd};
    long r = mcl_ioctl(dev_fd, MC_RM_IOWR(NV_ESC_ALLOC_OS_EVENT, nv_ioctl_alloc_os_event_t), &ev);

    if (r != 0 || ev.Status != NV_OK) {
        MC_ERROR_LOG("ALLOC_OS_EVENT syscall=%ld status=0x%x", r, ev.Status);
        return mcl_ioctl_status(r, &ev.Status);
    }

    return NV_OK;
}

/* NV_ESC_SYS_PARAMS on the control fd.  The memblock size is the caller's:
 * gpu/init.c sends the host's, as libcuda does (mc__memblock_bytes). */
NV_STATUS mc__rm_sys_params(int ctl_fd, NvU64 memblock_size) {
    nv_ioctl_sys_params_t sp = {.memblock_size = memblock_size};
    long r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_SYS_PARAMS, nv_ioctl_sys_params_t), &sp);

    if (r != 0) {
        MC_ERROR_LOG("SYS_PARAMS: %s", strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    return NV_OK;
}
