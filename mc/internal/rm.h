/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * internal/rm.h — RM ioctl wrappers implemented by driver/rm.c.
 *
 * Split out of the former mc_internal.h.  Library-internal: none of these
 * are exported from libmc.so (see mc/libmc.map).
 */
#ifndef MC_INTERNAL_RM_H
#define MC_INTERNAL_RM_H

#include <stdbool.h>
#include <stddef.h>

#include "nvtypes.h"
#include "nvstatus.h"
#include "nvos.h" /* NVOS02_PARAMETERS */

typedef enum {
  MC_RM_VERSION_ERROR    = -1,
  MC_RM_VERSION_OK       = 0,
  MC_RM_VERSION_MISMATCH = 1,
} mc_rm_version_result_t;

mc_rm_version_result_t rm_check_driver_version(int ctl_fd,
                                                const char *expected,
                                                char *actual,
                                                size_t actual_size);
/* Every wrapper below returns the NV_STATUS of what it did: RM's own
 * status, or NV_ERR_OPERATING_SYSTEM when a syscall failed (errno is
 * logged).  Results come back through the trailing out-parameters, which
 * are written only on NV_OK. */
NV_STATUS rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent,
                         NvHandle h_target, const char *label);
NV_STATUS rm_alloc(int ctl_fd, NvHandle root, NvHandle parent, NvU32 hclass,
                   void *alloc_params, NvHandle *out_handle);
NV_STATUS rm_alloc_as(int ctl_fd, NvHandle root, NvHandle parent, NvU32 hclass,
                      void *alloc_params, NvHandle handle,
                      NvHandle *out_handle);
/* `alignment` is the caller's: the architecture descriptor's
 * lay.vidmem_align_bytes. */
NV_STATUS rm_alloc_vidmem(int ctl_fd, NvHandle root, NvHandle device,
                          NvU64 size, NvU64 alignment, NvHandle *out_handle,
                          NvU64 *out_phys);
NV_STATUS rm_register_client_fd(int ctl_fd, int dev_fd);
/* Cached (write-back) host memory — the default, and what every buffer a
 * user program reads should use. */
NV_STATUS rm_alloc_sysmem_at(int ctl_fd, const char *dev_path, NvHandle root,
                             NvHandle device, NvU64 size, void *want_va,
                             NvHandle *out_handle, void **out_cpu_va);
/* Write-combined host memory — control plane only (pushbuffer, GPFIFO,
 * USERD, semaphores, QMD/CB0/SASS).  Host-write, GPU-read; do not use for
 * anything the host reads back. */
NV_STATUS rm_alloc_sysmem_wc_at(int ctl_fd, const char *dev_path, NvHandle root,
                                NvHandle device, NvU64 size, void *want_va,
                                NvHandle *out_handle, void **out_cpu_va);
NV_STATUS rm_register_user_memory(int ctl_fd, const char *dev_path,
                                  NvHandle root, NvHandle device,
                                  void *page_base, NvU64 page_covered_size,
                                  NvHandle *out_handle);
/* Allocate a vidmem region and ALSO produce a host-visible BAR1
 * alias for it via NV04_MAP_MEMORY with NVOS33_FLAGS_MAPPING_REFLECTED.
 * Result: PBDMA / SM see the FB allocation through the GPU MMU; the
 * host gets `*out_cpu_va` pointing at the same bytes through BAR1.
 *
 * `want_va`, if non-NULL, anchors the BAR1 mmap into the Paper-F1 VA
 * pool (caller pre-reserves via va_pool_reserve).  Pass NULL to let
 * the kernel choose the CPU VA (rare; FB-carrier callers always
 * anchor).  Nothing leaks on failure: the helper rolls back. */
NV_STATUS rm_alloc_vidmem_bar1_at(int ctl_fd, const char *dev_path,
                                  NvHandle client, NvHandle device, NvU64 size,
                                  NvU64 alignment, void *want_va,
                                  NvHandle *out_handle, void **out_cpu_va);
/* `flags`: NV_VASPACE_ALLOCATION_FLAGS_IS_EXTERNALLY_OWNED for the VA space
 * UVM registers, 0 for a carrier.  See rm.c. */
NV_STATUS rm_alloc_vaspace(int ctl_fd, NvU32 hclass, NvHandle root,
                           NvHandle device, NvU32 flags, NvHandle *out_handle);
NV_STATUS rm_alloc_virtual_memory(int ctl_fd, NvHandle root, NvHandle device,
                                  NvHandle h_vaspace, NvU64 size,
                                  NvHandle *out_handle, NvU64 *out_base);
NV_STATUS rm_map_memory_dma(int ctl_fd, NvHandle client, NvHandle device,
                            NvHandle h_virt, NvHandle h_memory,
                            NvU64 mem_offset, NvU64 size, NvU64 want_offset,
                            NvU64 *out_gpu_va);
NV_STATUS rm_unmap_memory_dma(int ctl_fd, NvHandle client, NvHandle device,
                              NvHandle h_virt, NvHandle h_memory,
                              NvU64 dma_offset);
NV_STATUS rm_alloc_memory(int ctl_fd, const char *dev_path,
                          NVOS02_PARAMETERS *params, int *out_alloc_fd);
NV_STATUS rm_map_memory_ex(int ctl_fd, const char *dev_path, NvHandle client,
                           NvHandle device, NvHandle hmem, NvU64 offset,
                           NvU64 length, NvU32 flags, void *want_addr,
                           void **out_cpu, NvP64 *out_rm_address);
NV_STATUS rm_unmap_memory(int ctl_fd, NvHandle client, NvHandle device,
                          NvHandle hmem, NvP64 rm_address);
NV_STATUS rm_map_memory_at(int ctl_fd, const char *dev_path, NvHandle client,
                           NvHandle parent, NvHandle h_memory, NvU64 mem_offset,
                           NvU64 size, NvU32 flags, void *want_cpu_va,
                           void **out_cpu);
NV_STATUS rm_map_memory(int ctl_fd, const char *dev_path, NvHandle client,
                        NvHandle parent, NvHandle h_memory, NvU64 mem_offset,
                        NvU64 size, NvU32 flags, void **out_cpu);
NV_STATUS rm_control(int ctl_fd, NvHandle client, NvHandle object, NvU32 cmd,
                     void *params, NvU32 params_size);

/* NV2080_CTRL_CMD_MC_GET_ARCH_INFO on a subdevice.
 * `implementation` is only meaningful together with `architecture` -- the
 * values are namespaced per architecture. */
NV_STATUS rm_get_arch_info(int ctl_fd, NvHandle h_client, NvHandle h_subdevice,
                           NvU32 *out_architecture, NvU32 *out_implementation,
                           NvU32 *out_revision);

/* NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2 on a DEVICE (not a subdevice).
 * Writes at most `max_classes` entries and stores the count in *out_count.
 * V2 is used deliberately: the V1 form embeds an NvP64 pointer that would
 * need marshalling, while V2 is a flat struct that round-trips through the
 * ordinary control path. */
NV_STATUS rm_get_classlist(int ctl_fd, NvHandle h_client, NvHandle h_device,
                           NvU32 *out_classes, NvU32 max_classes,
                           NvU32 *out_count);

NV_STATUS rm_alloc_root(int ctl_fd, NvHandle *out_client);
NV_STATUS rm_alloc_device(int ctl_fd, NvHandle root, NvU32 device_id,
                          NvHandle *out_device);
NV_STATUS rm_alloc_subdevice(int ctl_fd, NvHandle root, NvHandle device,
                             NvHandle *out_subdevice);
/* Channel-object allocators.  The caller passes the class: this layer
 * knows the parameter structs, not which architecture uses which class. */
NV_STATUS rm_alloc_tsg(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle device,
                       NvU32 engine_type, NvHandle vaspace, NvHandle *out_tsg);
NV_STATUS rm_alloc_channel(int ctl_fd, NvU32 hclass, NvHandle root,
                           NvHandle tsg, NvU64 gp_fifo_offset,
                           NvU32 gp_fifo_entries, NvU32 engine_type,
                           NvHandle h_userd, NvU64 userd_offset,
                           NvHandle *out_channel);
NV_STATUS rm_alloc_ce(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle channel,
                      NvU32 engine_type, NvHandle *out_ce);
NV_STATUS rm_alloc_compute(int ctl_fd, NvU32 hclass, NvHandle root,
                           NvHandle channel, NvHandle *out_compute);
NV_STATUS rm_gpfifo_schedule(int ctl_fd, NvHandle h_client, NvHandle h_channel);
NV_STATUS rm_channel_disable(int ctl_fd, NvHandle h_client, NvHandle h_channel);

#endif /* MC_INTERNAL_RM_H */
