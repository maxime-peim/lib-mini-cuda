/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/gpu.h — mc_gpu_t, one GPU's objects as a context borrows them from
 * mc_driver_init: the RM client and UVM fd, and the GPU's handles.  They live
 * as long as the process, as libcuda's cuInit state does; a context never frees
 * them.  The functions that hand them out are in gpu/init.h.
 */
#ifndef MC_GPU_GPU_H
#define MC_GPU_GPU_H

#include "gpu/device_table.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <stdint.h>

typedef struct {
    int ctl_fd;
    int uvm_fd;
    bool uvm_pageable; /* UVM_PAGEABLE_MEM_ACCESS */
    NvHandle client;
    NvHandle h_device;
    NvHandle h_subdevice;
    NvHandle h_vaspace; /* externally owned, UVM's; every context's TSGs use it */
    NvHandle h_usermode;
    volatile uint8_t *usermode_cpu;
    NvHandle h_p2p;
    NvU64 p2p_va_space_token;
    NvU8 inst_uuid[16]; /* UVM_REGISTER_GPU's instance UUID */
    const mc_dev_info_t *info;
    /* The shader windows in the UVM VA space, inside mc_driver_init's
     * reservation; 0 when no backend knows the GPU. */
    NvU64 lmem_window;
    NvU64 smem_window;
} mc_gpu_t;

#endif /* MC_GPU_GPU_H */
