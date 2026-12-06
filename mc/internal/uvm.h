/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * internal/uvm.h — UVM ioctl wrappers implemented by driver/uvm.c.
 *
 * Split out of the former mc_internal.h.  UVM-managed memory follows the
 * UVM external-range path; there is deliberately no NV04_MAP_MEMORY_DMA
 * route here.
 */
#ifndef MC_INTERNAL_UVM_H
#define MC_INTERNAL_UVM_H

#include "nvtypes.h"
#include "nvstatus.h"
#include "nvCpuUuid.h"      /* NV_UUID_LEN */

/* Same convention as internal/rm.h: each returns the NV_STATUS of what it
 * did (NV_ERR_OPERATING_SYSTEM for a failed syscall), results through
 * out-parameters. */
NV_STATUS uvm_open(int *out_uvm_fd, int *out_mm_fd);
NV_STATUS uvm_setup(int ctl_fd, int dev_fd, NvHandle h_client,
                    NvHandle h_subdevice, NvHandle h_vaspace,
                    NvU8 out_inst_uuid[NV_UUID_LEN], int *out_uvm_fd,
                    int *out_uvm_mm_fd);
NV_STATUS uvm_register_channel(int uvm_fd, int dev_fd, NvHandle h_client,
                               const NvU8 inst_uuid[NV_UUID_LEN],
                               NvHandle h_channel, NvU64 base, NvU64 length);
/* UVM_MAP_EXTERNAL_ALLOCATION alone, into an existing external range:
 * read-write-atomic, default caching, on the one GPU `inst_uuid`.
 * `dev_fd` is the rmCtrlFd UVM resolves h_client through. */
NV_STATUS uvm_map_external_allocation(int uvm_fd, int dev_fd, NvHandle h_client,
                                      const NvU8 inst_uuid[NV_UUID_LEN],
                                      NvHandle hMemory, NvU64 base, NvU64 size,
                                      NvU64 offset, const char *label);
/* Map hMemory at GPU VA `base`.  The caller picks the VA. */
NV_STATUS uvm_map_buffer_range_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                  const NvU8 inst_uuid[NV_UUID_LEN],
                                  NvHandle h_memory, NvU64 base, NvU64 size,
                                  NvU64 offset, const char *label);
NV_STATUS uvm_free_range(int uvm_fd, NvU64 base, const char *label);
NV_STATUS uvm_unregister_channel(int uvm_fd, NvHandle h_client,
                                 NvHandle h_channel);
NV_STATUS uvm_unmap_buffer(int uvm_fd, const NvU8 inst_uuid[NV_UUID_LEN],
                           NvU64 gpu_va, NvU64 size, const char *label);
NV_STATUS uvm_unregister_gpu_vaspace(int        uvm_fd,
                                     const NvU8 inst_uuid[NV_UUID_LEN]);
NV_STATUS uvm_unregister_gpu(int uvm_fd, const NvU8 inst_uuid[NV_UUID_LEN]);

#endif /* MC_INTERNAL_UVM_H */
