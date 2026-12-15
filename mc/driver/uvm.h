/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/uvm.h — UVM ioctl wrappers implemented by driver/uvm.c, one per ioctl.
 * UVM-managed memory follows the UVM external-range path; there is deliberately no
 * NV04_MAP_MEMORY_DMA route here.  The suffixes are those of driver/rm.h: `_at`
 * where the caller picks the VA a mapping lands at.
 */
#ifndef MC_DRIVER_UVM_H
#define MC_DRIVER_UVM_H

#include <nvtypes.h>

#include <nvCpuUuid.h> /* NV_UUID_LEN */
#include <nvstatus.h>

/* Each returns the NV_STATUS of what it did (NV_ERR_OPERATING_SYSTEM for a failed
 * syscall), results through out-parameters.  The caller sequences the calls and
 * decides what a failure means. */
NV_STATUS mc__uvm_open(int *out_uvm_fd, int *out_mm_fd);
NV_STATUS mc__uvm_pageable_mem_access(int uvm_fd, bool *out_pageable);
NV_STATUS mc__uvm_register_gpu_uuid(int uvm_fd, const NvU8 phys_uuid[NV_UUID_LEN],
                                    NvU8 out_inst_uuid[NV_UUID_LEN]);
NV_STATUS mc__uvm_pageable_mem_access_on_gpu(int uvm_fd, const NvU8 uuid[NV_UUID_LEN],
                                             bool *out_pageable);
NV_STATUS mc__uvm_register_gpu_vaspace(int uvm_fd, int dev_fd, NvHandle h_client,
                                       const NvU8 inst_uuid[NV_UUID_LEN], NvHandle h_vaspace);
NV_STATUS mc__uvm_register_channel(int uvm_fd, int dev_fd, NvHandle h_client,
                                   const NvU8 inst_uuid[NV_UUID_LEN], NvHandle h_channel,
                                   NvU64 base, NvU64 length);

/* UVM_CREATE_EXTERNAL_RANGE over reserved CPU VA at `base`: UVM owns its PTEs,
 * which mc__uvm_map_external_allocation_at then fills. */
NV_STATUS mc__uvm_create_external_range_at(int uvm_fd, NvU64 base, NvU64 size, const char *label);

/* UVM_MAP_EXTERNAL_ALLOCATION alone, at `base` in an existing external range:
 * read-write-atomic, default caching, on the one GPU `inst_uuid`.  `dev_fd` is the
 * rmCtrlFd UVM resolves h_client through. */
NV_STATUS mc__uvm_map_external_allocation_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                             const NvU8 inst_uuid[NV_UUID_LEN], NvHandle hMemory,
                                             NvU64 base, NvU64 size, NvU64 offset,
                                             const char *label);

/* Map hMemory at GPU VA `base`: the external range, then its PTEs.  The caller
 * picks the VA. */
NV_STATUS mc__uvm_map_buffer_range_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                      const NvU8 inst_uuid[NV_UUID_LEN], NvHandle h_memory,
                                      NvU64 base, NvU64 size, NvU64 offset, const char *label);
NV_STATUS mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label);
NV_STATUS mc__uvm_validate_va_range(int uvm_fd, NvU64 base, NvU64 length);
NV_STATUS mc__uvm_disable_read_duplication(int uvm_fd, NvU64 base, NvU64 length);
NV_STATUS mc__uvm_alloc_semaphore_pool(int uvm_fd, NvU64 base, NvU64 length,
                                       const NvU8 inst_uuid[NV_UUID_LEN]);

/* A migration to `uuid` (a GPU, or NV_PROCESSOR_UUID_CPU_DEFAULT with
 * `cpu_numa_node`).  With a `semaphore`, a cell of a semaphore pool, it is
 * asynchronous and UVM signals it by writing `payload` there; with none it
 * completes before the call returns. */
NV_STATUS mc__uvm_migrate(int uvm_fd, NvU64 base, NvU64 length, const NvU8 uuid[NV_UUID_LEN],
                          NvS32 cpu_numa_node, NvU64 semaphore, NvU32 payload);

/* UVM_DISCARD over whole pages: their contents need not be kept.  `flags` is
 * 0 or UVM_DISCARD_FLAGS_UNMAP. */
NV_STATUS mc__uvm_discard(int uvm_fd, NvU64 base, NvU64 length, NvU64 flags);
NV_STATUS mc__uvm_enable_read_duplication(int uvm_fd, NvU64 base, NvU64 length);
NV_STATUS mc__uvm_set_accessed_by(int uvm_fd, NvU64 base, NvU64 length,
                                  const NvU8 uuid[NV_UUID_LEN]);

/* `cpu_numa_node` is what libcuda passes: 0 for a GPU, -1 for the CPU. */
NV_STATUS mc__uvm_set_preferred_location(int uvm_fd, NvU64 base, NvU64 length,
                                         const NvU8 uuid[NV_UUID_LEN], NvS32 cpu_numa_node);
NV_STATUS mc__uvm_unset_accessed_by(int uvm_fd, NvU64 base, NvU64 length,
                                    const NvU8 uuid[NV_UUID_LEN]);
NV_STATUS mc__uvm_unset_preferred_location(int uvm_fd, NvU64 base, NvU64 length);
NV_STATUS mc__uvm_unregister_channel(int uvm_fd, NvHandle h_client, NvHandle h_channel);
NV_STATUS mc__uvm_unmap_buffer(int uvm_fd, const NvU8 inst_uuid[NV_UUID_LEN], NvU64 gpu_va,
                               NvU64 size, const char *label);
NV_STATUS mc__uvm_unregister_gpu_vaspace(int uvm_fd, const NvU8 inst_uuid[NV_UUID_LEN]);

/* UVM_ENABLE_PEER_ACCESS / UVM_DISABLE_PEER_ACCESS between two registered GPUs,
 * named by their instance UUIDs. */
NV_STATUS mc__uvm_enable_peer_access(int uvm_fd, const NvU8 a[NV_UUID_LEN],
                                     const NvU8 b[NV_UUID_LEN]);
NV_STATUS mc__uvm_disable_peer_access(int uvm_fd, const NvU8 a[NV_UUID_LEN],
                                      const NvU8 b[NV_UUID_LEN]);

#endif /* MC_DRIVER_UVM_H */
