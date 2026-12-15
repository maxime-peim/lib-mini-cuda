/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/rm_channel.c — the channel stack: the TSG (KEPLER_CHANNEL_GROUP_A), the
 * GPFIFO channel on it (HOPPER_CHANNEL_GPFIFO_A), the copy-engine and compute
 * objects on that channel, GPFIFO scheduling, and the disable that precedes a
 * teardown.  The caller passes the class and the engine: this layer knows the
 * parameter structs, not which architecture uses which.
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
#include <class/cl9067.h>        /* FERMI_CONTEXT_SHARE_A */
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
#include <ctrl/ctrl2080/ctrl2080gr.h>  /* GR_GET_CTX_BUFFER_SIZE */
#include <ctrl/ctrl2080/ctrl2080mc.h>  /* MC_GET_ARCH_INFO */
#include <ctrl/ctrl503c.h>             /* REGISTER_VIDMEM, REGISTER_VA_SPACE */
#include <ctrl/ctrla06c.h>             /* NVA06C_CTRL_CMD_GPFIFO_SCHEDULE */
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

/*
 * Allocate a KEPLER_CHANNEL_GROUP_A (TSG, class 0xA06C).  Every channel
 * on Volta+ must be a TSG member; the TSG carries the engine type and
 * VA space that the channel inherits.  engine_type MUST match the CE
 * object's engineType at CE-alloc time (the TSG engine-Id
 * cross-check in kernel_channel.c), so the caller passes the value
 * channel/engine.c's mc__pick_non_grce_lce chose to mc__rm_alloc_tsg, mc__rm_alloc_channel
 * and mc__rm_alloc_ce alike.
 */
NV_STATUS mc__rm_alloc_tsg(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle device,
                           NvU32 engine_type, NvHandle vaspace, NvHandle *out_tsg) {
    NV_CHANNEL_GROUP_ALLOCATION_PARAMETERS tsg_params = {
        .engineType = engine_type,
        .hVASpace = vaspace,
    };
    return mc__rm_alloc(ctl_fd, root, device, hclass, &tsg_params, out_tsg);
}

/*
 * Allocate a HOPPER_CHANNEL_GPFIFO_A (class 0xC86F) parented on a TSG.
 * Two invariants:
 *   - spec->engine_type, when set, must match the TSG's engineType (the
 *     TSG engine-Id cross-check in kernel_channel.c).
 *   - hVASpace and hHandleVASpace MUST be zero when the parent is a
 *     TSG — the channel inherits the TSG's VA space.  kernel_channel.c
 *     rejects non-zero channel-level VAS fields for TSG-parented
 *     channels.  We never set them.  hHandleVASpace exists only in
 *     driver releases that have it (MC_NV_HAVE_CHANNEL_HANDLE_VASPACE).
 * spec->h_error is a sysmem memory handle RM fills with an NvNotification when
 * the channel hits a robust-channel error (krcErrorWriteNotifier), or 0.
 * spec->gpfifo_offset is the GPU VA of the GPFIFO ring (under UVM, equals the
 * CPU VA -- Paper F1).  spec->h_userd + userd_offset identify the channel's
 * USERD slot inside a caller-provided memory handle.  A channel in a TSG with
 * a context share names it in spec->h_share, as libcuda's graphics channels do.
 */
NV_STATUS mc__rm_alloc_channel(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle tsg,
                               const mc_rm_channel_spec_t *spec, NvHandle *out_channel) {
    NV_CHANNEL_ALLOC_PARAMS chan_params = {
        .hObjectError = spec->h_error,
        .gpFifoOffset = spec->gpfifo_offset,
        .gpFifoEntries = spec->gpfifo_entries,
        .flags = spec->flags,
        .hContextShare = spec->h_share,
        .engineType = spec->engine_type,
        .hUserdMemory[0] = spec->h_userd,
        .userdOffset[0] = spec->userd_offset,
        .hVASpace = 0,
#if MC_NV_HAVE_CHANNEL_HANDLE_VASPACE
        .hHandleVASpace = 0,
#endif
    };
    return mc__rm_alloc(ctl_fd, root, tsg, hclass, &chan_params, out_channel);
}

/*
 * Allocate a copy-engine object (`hclass`, the architecture's DMA_COPY class)
 * parented on a channel.  Every DMA_COPY class from MAXWELL_DMA_COPY_A through
 * BLACKWELL_DMA_COPY_B takes NVB0B5_ALLOCATION_PARAMETERS (resource_list.h),
 * so the shape is shared.  Passing nullptr alloc params on Hopper silently
 * resets runlistId to 0 (GR-shared), so the caller always names the engine:
 * an NV2080_ENGINE_TYPE with VERSION_1, a copy-engine instance with VERSION_0.
 * libcuda's channel pool uses VERSION_0 (cards/init/cuCtxCreate.md).
 */
NV_STATUS mc__rm_alloc_ce(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle channel, NvU32 version,
                          NvU32 engine, NvHandle *out_ce) {
    NVB0B5_ALLOCATION_PARAMETERS ce_params = {
        .version = version,
        .engineType = engine,
    };
    return mc__rm_alloc(ctl_fd, root, channel, hclass, &ce_params, out_ce);
}

NV_STATUS mc__rm_alloc_share(int ctl_fd, NvHandle root, NvHandle tsg, NvHandle vaspace, NvU32 flags,
                             NvHandle *out_share) {
    NV_CTXSHARE_ALLOCATION_PARAMETERS share_params = {
        .hVASpace = vaspace,
        .flags = flags,
    };
    return mc__rm_alloc(ctl_fd, root, tsg, FERMI_CONTEXT_SHARE_A, &share_params, out_share);
}

/*
 * Allocate a HOPPER_COMPUTE_A (compute engine object, class 0xCBC0)
 * parented on a channel.  resource_list.h marks NV_GR_ALLOCATION_PARAMETERS
 * as RS_OPTIONAL so we can pass nullptr — but libcuda always passes a
 * filled-in struct (version=2, size=sizeof, flags=0).  Match that.
 */
NV_STATUS mc__rm_alloc_compute(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle channel,
                               NvHandle *out_compute) {
    NV_GR_ALLOCATION_PARAMETERS gr_params = {
        .version = 2,
        .flags = 0,
        .size = sizeof(NV_GR_ALLOCATION_PARAMETERS),
        .caps = 0,
    };
    return mc__rm_alloc(ctl_fd, root, channel, hclass, &gr_params, out_compute);
}

/*
 * NVA06F_CTRL_CMD_GPFIFO_SCHEDULE with bEnable=1 places the channel's
 * TSG on the engine's runlist.  After this call, PBDMA will dispatch
 * the channel once the VF doorbell wakes the scheduler.
 */
NV_STATUS mc__rm_gpfifo_schedule(int ctl_fd, NvHandle h_client, NvHandle h_channel) {
    NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS sched = {.bEnable = NV_TRUE};
    return mc__rm_control(ctl_fd, h_client, h_channel, NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, &sched,
                          sizeof(sched));
}

/*
 * Counterpart to mc__rm_gpfifo_schedule — bEnable=FALSE removes the channel
 * from the runlist.  Required before freeing the channel handle,
 * otherwise RM client teardown may race with in-flight GPU work.
 *
 * Teardown-tolerant: inlines the RM_CONTROL ioctl rather than calling
 * mc__rm_control() (which returns -1 on failure but WE want to keep going
 * even on non-OK status) and WARNs on error.
 */
NV_STATUS mc__rm_channel_disable(int ctl_fd, NvHandle h_client, NvHandle h_channel) {
    NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS sched = {};
    NVOS54_PARAMETERS p = {};
    long r;
    sched.bEnable = NV_FALSE;
    p.hClient = h_client;
    p.hObject = h_channel;
    p.cmd = NVA06F_CTRL_CMD_GPFIFO_SCHEDULE;
    p.params = (NvP64)(uintptr_t)&sched;
    p.paramsSize = sizeof(sched);
    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_CONTROL, NVOS54_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_WARN_LOG("mc__rm_channel_disable rmStatus=0x%x", p.status);
    }

    return mcl_ioctl_status(r, &p.status);
}

NV_STATUS mc__rm_tsg_schedule(int ctl_fd, NvHandle h_client, NvHandle h_tsg, bool enable) {
    NVA06C_CTRL_GPFIFO_SCHEDULE_PARAMS sched = {.bEnable = enable ? NV_TRUE : NV_FALSE};
    NV_STATUS st = mc__rm_control(ctl_fd, h_client, h_tsg, NVA06C_CTRL_CMD_GPFIFO_SCHEDULE, &sched,
                                  sizeof(sched));

    if (st != NV_OK) {
        MC_WARN_LOG("NVA06C_CTRL_CMD_GPFIFO_SCHEDULE(%d) on TSG 0x%x: 0x%x", (int)enable, h_tsg,
                    st);
    }

    return st;
}

NV_STATUS mc__rm_gr_ctx_buffer_size(int ctl_fd, NvHandle h_client, NvHandle h_subdevice,
                                    NvHandle h_channel, NvU64 *out_bytes) {
    NV2080_CTRL_GR_GET_CTX_BUFFER_SIZE_PARAMS p = {.hChannel = h_channel};
    NV_STATUS st = mc__rm_control(ctl_fd, h_client, h_subdevice,
                                  NV2080_CTRL_CMD_GR_GET_CTX_BUFFER_SIZE, &p, sizeof(p));

    if (st == NV_OK) {
        *out_bytes = p.totalBufferSize;
    }

    return st;
}
