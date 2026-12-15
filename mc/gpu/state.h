/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/state.h — the process state mc_driver_init builds, shared by the files
 * that keep it: gpu/init.c (the cuInit stages, which define it),
 * gpu/host_share.c (pinned host memory every GPU maps) and gpu/acquire.c
 * (contexts and peer links taking a GPU).  Everything else reads it through
 * gpu/init.h.  All of it is written under mc__drv.lock.
 */
#ifndef MC_GPU_STATE_H
#define MC_GPU_STATE_H

#include "driver/rm.h"
#include "gpu/device_table.h"
#include "gpu/gpu.h"
#include "hal/arch.h"

#include <nvtypes.h>

#include <nv-ioctl.h>  /* nv_ioctl_card_info_t */
#include <nvCpuUuid.h> /* NV_UUID_LEN */
#include <nvlimits.h>  /* NV_MAX_DEVICES */
#include <nvstatus.h>

#include <pthread.h>
#include <string.h>

/* Per-GPU state: the table entry plus the objects libcuda keeps for it. */
typedef struct {
    mc_dev_info_t info;
    /* libcuda opens /dev/nvidiaN afresh for each of its three REGISTER_FD
     * rounds; the third fd carries ALLOC_OS_EVENT. */
    int fds[3];
    NvHandle h_device;
    NvHandle h_subdevice;
    NvHandle h_vaspace;     /* the externally owned FERMI VA space (UVM's) */
    NvHandle h_vaspace_own; /* the one RM manages, from 0x5000000 */
    NvHandle h_p2p;
    NvU64 p2p_token;
    NvHandle h_usermode;
    void *usermode_cpu;
    NvU8 inst_uuid[NV_UUID_LEN];
    int contexts;               /* mc__gpu_acquire count */
    int peer_holds;             /* pair links holding this GPU's VA space registration */
    const mc_arch_desc_t *arch; /* nullptr when no backend knows the GPU */
    NvU64 lmem_window;          /* the shader windows, in mc__drv.windows */
    NvU64 smem_window;
    mc_gpu_t lent;
} mc_gpu_slot_t;

/* Two GPUs' peer link.  UVM enables peer access per unordered pair, so one
 * link serves pools granting in either direction, as libcuda's does. */
typedef struct {
    int links;      /* mc__gpu_peer_link count, both directions */
    NvHandle h_p2p; /* NV50_P2P, made by the first link */
    int held;       /* probe index of the first link's peer, whose VA space it holds */
} mc_gpu_pair_t;

/* The process state.  Written only under `lock` and only by mc_driver_init;
 * `ready` is set last, after a successful attempt. */
typedef struct {
    pthread_mutex_t lock;
    bool ready;
    int ctl_fd;
    int uvm_fd;
    int uvm_mm_fd;
    bool uvm_pageable;
    NvHandle client;
    /* Explicit handles for every object below the root client.  The roots
     * are RM's own; libcuda's first object is h3. */
    NvHandle next_handle;
    nv_ioctl_card_info_t cards[NV_MAX_DEVICES];
    mc_gpu_slot_t gpus[MC_MAX_DEVICES];                  /* probe order */
    mc_gpu_pair_t pairs[MC_MAX_DEVICES][MC_MAX_DEVICES]; /* [lower][higher] probe index */
    int ordinals;                                        /* CUDA_VISIBLE_DEVICES count */
    int ord_to_probe[MC_MAX_DEVICES];
    void *windows;     /* the shader windows' reservation (reserve_windows) */
    NvU64 windows_bytes;
    bool va_pool_held; /* mc_driver_init's reference on the VA pool (va_pool_up) */
} mc_gpu_state_t;

extern mc_gpu_state_t mc__drv;

/* The next of libcuda's handle numbers. */
static inline NvHandle mc__gpu_take_handle(void) {
    return mc__drv.next_handle++;
}

/* Allocate `cls` under `parent` at the handle libcuda's numbering chose.  RM
 * writes the handle back, which is the one passed in, so the out value is
 * discarded. */
static inline NV_STATUS mc__gpu_alloc_as(NvHandle parent, NvU32 cls, void *params,
                                         NvHandle handle) {
    NvHandle echoed = 0;

    return mc__rm_alloc_with_handle(mc__drv.ctl_fd, mc__drv.client, parent, cls, params, handle,
                                    &echoed);
}

/* The GPU of CUDA ordinal `ordinal`, or nullptr before mc_driver_init has
 * succeeded or for a bad ordinal. */
static inline mc_gpu_slot_t *mc__gpu_at(int ordinal) {
    if (!mc__drv.ready || ordinal < 0 || ordinal >= mc__drv.ordinals) {
        return nullptr;
    }

    return &mc__drv.gpus[mc__drv.ord_to_probe[ordinal]];
}

/* The process GPU behind a view lent out, or nullptr. */
static inline mc_gpu_slot_t *mc__gpu_of(const mc_gpu_t *lent) {
    for (int i = 0; i < MC_MAX_DEVICES; i++) {
        if (&mc__drv.gpus[i].lent == lent) {
            return &mc__drv.gpus[i];
        }
    }

    return nullptr;
}

/* The read-only view of `gpu` lent to a context or a query. */
static inline mc_gpu_t mc__gpu_view_of(const mc_gpu_slot_t *gpu) {
    mc_gpu_t v = {
        .ctl_fd = mc__drv.ctl_fd,
        .uvm_fd = mc__drv.uvm_fd,
        .uvm_pageable = mc__drv.uvm_pageable,
        .client = mc__drv.client,
        .h_device = gpu->h_device,
        .h_subdevice = gpu->h_subdevice,
        .h_vaspace = gpu->h_vaspace,
        .h_usermode = gpu->h_usermode,
        .usermode_cpu = gpu->usermode_cpu,
        .h_p2p = gpu->h_p2p,
        .p2p_va_space_token = gpu->p2p_token,
        .info = &gpu->info,
        .lmem_window = gpu->lmem_window,
        .smem_window = gpu->smem_window,
    };
    memcpy(v.inst_uuid, gpu->inst_uuid, NV_UUID_LEN);
    return v;
}

#endif /* MC_GPU_STATE_H */
