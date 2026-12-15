/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/rm_memory.h — the RM memory wrappers implemented by driver/rm_memory.c:
 * vidmem, host system memory, OS descriptors, the carriers that map them into a VA
 * space, and their CPU mappings.  The suffix rule is stated in driver/rm.h.
 * Library-internal.
 */
#ifndef MC_DRIVER_RM_MEMORY_H
#define MC_DRIVER_RM_MEMORY_H

#include <nvtypes.h>

#include <nvos.h>
#include <nvstatus.h>

#include <stddef.h>

/* `alignment` is the caller's: the architecture descriptor's
 * lay.vidmem_align_bytes. */
NV_STATUS mc__rm_alloc_vidmem(int ctl_fd, NvHandle root, NvHandle device, NvU64 size,
                              NvU64 alignment, NvHandle *out_handle, NvU64 *out_phys);

/* A device block of `size` bytes (a 2 MiB multiple), 2 MiB aligned, its pages as
 * RM places them (ALLOW_NONCONTIGUOUS, as libcuda asks).
 * `cached` sets COHERENCY_CACHED, as libcuda's pool chunks have it. */
NV_STATUS mc__rm_alloc_device_block(int ctl_fd, NvHandle root, NvHandle device, NvU64 size,
                                    bool cached, NvHandle *out_handle);

/* A host block at `va`, as libcuda allocates one for cuMemHostAlloc(WRITECOMBINED):
 * system memory mapped at `va` with MAP_FIXED.  *out_rm_map is the key
 * mc__rm_unmap_memory takes. */
NV_STATUS mc__rm_alloc_sysmem_block_at(int ctl_fd, NvHandle root, NvHandle device, NvU64 va,
                                       NvU64 size, bool write_combined, NvHandle *out_handle,
                                       NvP64 *out_rm_map);

/* Cached (write-back) host memory at `want_va` (or RM's choice when nullptr): the
 * default, and what every buffer a user program reads should use. */
NV_STATUS mc__rm_alloc_sysmem_at(int ctl_fd, const char *dev_path, NvHandle root, NvHandle device,
                                 NvU64 size, void *want_va, NvHandle *out_handle,
                                 void **out_cpu_va);

/* Write-combined host memory, control plane only (pushbuffer, GPFIFO, USERD,
 * semaphores, QMD/CB0/SASS).  Host-write, GPU-read; do not use for anything the host
 * reads back. */
NV_STATUS mc__rm_alloc_sysmem_wc_at(int ctl_fd, const char *dev_path, NvHandle root,
                                    NvHandle device, NvU64 size, void *want_va,
                                    NvHandle *out_handle, void **out_cpu_va);

/* An OS descriptor over the host pages at `va`, on the device fd `dev_fd`: RM pins
 * them and returns a handle UVM can map.  The device fd is required (see rm_memory.c). */
NV_STATUS mc__rm_alloc_os_descriptor_at(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                        NvU64 size, NvHandle *out_handle);

/* mc__rm_alloc_os_descriptor_at with the IO-memory flag word of cuMemHostRegister's
 * IOMEMORY, as libcuda sends it: RM refuses ordinary memory with NV_ERR_INVALID_FLAGS. */
NV_STATUS mc__rm_alloc_os_descriptor_io_at(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                           NvU64 size, NvHandle *out_handle);

/* Allocate a vidmem region and a host-visible BAR1 alias of it (NV04_MAP_MEMORY with
 * NVOS33_FLAGS_MAPPING_REFLECTED).  `want_va`, if non-nullptr, anchors the mapping;
 * nullptr lets the kernel choose the CPU VA.  Nothing leaks on failure. */
NV_STATUS mc__rm_alloc_vidmem_bar1_at(int ctl_fd, const char *dev_path, NvHandle client,
                                      NvHandle device, NvU64 size, NvU64 alignment, void *want_va,
                                      NvHandle *out_handle, void **out_cpu_va);

/* An NV50_MEMORY_VIRTUAL carrier in `hvaspace`: the handle NV04_MAP_MEMORY_DMA maps
 * through.  RM writes the GPU VA base it chose to *out_base. */
NV_STATUS mc__rm_alloc_virtual_memory(int ctl_fd, NvHandle root, NvHandle device,
                                      NvHandle h_vaspace, NvU64 size, NvHandle *out_handle,
                                      NvU64 *out_base);

/* NV04_MAP_MEMORY_DMA: install PTEs for `h_memory` in the carrier `h_virt`, at
 * `want_offset` when nonzero or at RM's choice when 0.  Returns the GPU VA.  Named
 * for the NVIDIA call rather than `_at`: the caller picks the VA only sometimes. */
NV_STATUS mc__rm_map_memory_dma(int ctl_fd, NvHandle client, NvHandle device, NvHandle h_virt,
                                NvHandle h_memory, NvU64 mem_offset, NvU64 size, NvU64 want_offset,
                                NvU64 *out_gpu_va);

/* NV04_UNMAP_MEMORY_DMA: the counterpart to mc__rm_map_memory_dma. */
NV_STATUS mc__rm_unmap_memory_dma(int ctl_fd, NvHandle client, NvHandle device, NvHandle h_virt,
                                  NvHandle h_memory, NvU64 dma_offset);

/* NV_ESC_RM_ALLOC_MEMORY (NVOS02): system memory and OS descriptors.  `params` is
 * filled by the caller except the status; on NV_OK, *out_alloc_fd (if non-nullptr)
 * is the fd to mmap at offset 0, and otherwise it is closed. */
NV_STATUS mc__rm_alloc_memory(int ctl_fd, const char *dev_path, NVOS02_PARAMETERS *params,
                              int *out_alloc_fd);

/* NV_ESC_RM_MAP_MEMORY and the mmap that makes the mapping visible to the CPU, at
 * `want_addr` when non-nullptr.  *out_rm_address is RM's key for mc__rm_unmap_memory. */
NV_STATUS mc__rm_map_memory_at_ex(int ctl_fd, const char *dev_path, NvHandle client,
                                  NvHandle device, NvHandle hmem, NvU64 offset, NvU64 length,
                                  NvU32 flags, void *want_addr, void **out_cpu,
                                  NvP64 *out_rm_address);

/* NV_ESC_RM_UNMAP_MEMORY: drop RM's record of a CPU mapping, keyed by the
 * pLinearAddress mc__rm_map_memory_at_ex returned.  The caller munmaps. */
NV_STATUS mc__rm_unmap_memory(int ctl_fd, NvHandle client, NvHandle device, NvHandle hmem,
                              NvP64 rm_address);

/* mc__rm_map_memory_at_ex at `want_cpu_va`, without the RM key. */
NV_STATUS mc__rm_map_memory_at(int ctl_fd, const char *dev_path, NvHandle client, NvHandle parent,
                               NvHandle h_memory, NvU64 mem_offset, NvU64 size, NvU32 flags,
                               void *want_cpu_va, void **out_cpu);

/* mc__rm_map_memory_at with RM choosing the CPU VA. */
NV_STATUS mc__rm_map_memory(int ctl_fd, const char *dev_path, NvHandle client, NvHandle parent,
                            NvHandle h_memory, NvU64 mem_offset, NvU64 size, NvU32 flags,
                            void **out_cpu);

/* REGISTER_VIDMEM and UNREGISTER_VIDMEM on the GPU's NV50_THIRD_PARTY_P2P object:
 * register the whole allocation `h_mem` at its GPU VA; undo before the memory is
 * freed.  Registration maps nothing. */
NV_STATUS mc__rm_register_vidmem(int ctl_fd, NvHandle root, NvHandle p2p, NvHandle h_mem,
                                 NvU64 gpu_va, NvU64 size);
NV_STATUS mc__rm_unregister_vidmem(int ctl_fd, NvHandle root, NvHandle p2p, NvHandle h_mem);

#endif /* MC_DRIVER_RM_MEMORY_H */
