/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Memory: the allocators, host registration, mc_free, the synchronous copy
 * mc_memcpy, and the address and size queries.  Stream-ordered allocation is in
 * mc_mempool.h; managed-memory advice and range queries are in mc_uvm.h.
 */
#ifndef MC_MEM_H
#define MC_MEM_H

#include <mc/mc_types.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Allocate device memory, as cuMemAlloc.  The returned pointer is the GPU VA
 * cast to void *: do not dereference it from the CPU.  A request of at most
 * 2 MiB is a 512-byte-aligned piece of a 2 MiB device block, a larger one a
 * block of its own rounded up to 2 MiB; the GPU VA lies in a window of
 * reserved address space.
 *
 * MC_EINVAL for n == 0; MC_EALLOC when the memory cannot be had, a request
 * bigger than the device's free memory included.  *out_ptr is NULL on
 * failure.  Release with mc_free. */
MC_API mc_status_t mc_malloc_device(mc_ctx_t *ctx, size_t n, void **out_ptr);

/* Allocate pinned host memory, as cuMemAllocHost.  Stores the CPU VA in
 * *out_ptr, usable for direct CPU dereference; it is also the GPU VA (Paper
 * F1), so pass it directly to mc_memcpy.  A request of up to 2 MiB is a piece
 * of a shared pinned block, 512-byte aligned and addressable as requested.
 * MC_EINVAL for n == 0; MC_EALLOC when the memory cannot be had, with *out_ptr
 * NULL.  Release with mc_free.
 *
 * Host allocations are write-back cacheable.  That is
 * deliberate: write-combined memory reads back far slower (see
 * mc_malloc_host_wc for the figures).  libmc uses write-combining only for its
 * own control plane, which the caller never touches.
 *
 * CPU writes made before a copy are ordered ahead of it by the library, so no
 * flush is needed.  Only a write-combined
 * buffer that the CPU reads back is slow. */
MC_API mc_status_t mc_malloc_host(mc_ctx_t *ctx, size_t n, void **out_ptr);

/* Write-combined variant of mc_malloc_host, the analogue of
 * cuMemHostAlloc with CU_MEMHOSTALLOC_WRITECOMBINED, for buffers the CPU only writes (H2D staging).
 * Same status cases, same mc_free.  It is packed as mc_malloc_host packs it,
 * in blocks of its own.
 *
 * Measured on H100 PCIe (libcuda-research, Transfer performance findings): a
 * write-combined buffer reads back at ~32 MB/s against ~11.8 GB/s for a cached
 * one, because write-combined memory is uncached on the load path.  The DMA
 * gain is confined to small transfers: write-combined memory is not snooped
 * during DMA, which removes slow iterations rather than raising the ceiling.
 * A 4 MiB H2D runs at the same peak either way (51.6 GB/s) but averages 16%
 * higher write-combined; by 64 MiB the two are indistinguishable.  NVIDIA
 * documents up to 40% for the CUDA equivalent.  Use this only when the host
 * never reads the buffer back: one accidental read loop costs more than the
 * DMA gain saves.  mc_memcpy treats both variants identically. */
MC_API mc_status_t mc_malloc_host_wc(mc_ctx_t *ctx, size_t n, void **out_ptr);

/* A pitched 2D allocation, as cuMemAllocPitch: `height` rows of `width` bytes,
 * each row starting *pitch bytes after the last, the width rounded up to 512 as
 * libcuda rounds it.  `elem_size`, the size of the elements a kernel reads, must
 * be 4, 8 or 16, as libcuda requires.  One mc_malloc_device of pitch * height;
 * free with mc_free.  The pitch is stored in *pitch.  MC_EINVAL for a zero width
 * or height, another element size, an overflowing size, or a NULL pitch or
 * out_ptr; *out_ptr is NULL on failure. */
MC_API mc_status_t mc_malloc_pitch(mc_ctx_t *ctx, size_t width, size_t height, unsigned elem_size,
                                   size_t *pitch, void **out_ptr);

/* Allocate managed memory, as cuMemAllocManaged(CU_MEM_ATTACH_GLOBAL): one
 * address for the CPU and the GPU, the pages migrating to whichever touches
 * them.  UVM backs it on first touch, so nothing is pinned until then.  A
 * request of up to 2 MiB is a piece of a shared 2 MiB managed range, 512-byte
 * aligned and addressable as requested; the ranges sit in windows of their own,
 * placed by the kernel.  Free with mc_free.  MC_EINVAL for n == 0;
 * MC_EUNSUPPORTED when the context has no UVM; MC_EALLOC when the memory cannot
 * be had.  The VA is reserved for all of n, so a request of 1 TiB succeeds
 * with nothing backed until it is touched.  *out_ptr is NULL on failure. */
MC_API mc_status_t mc_malloc_managed(mc_ctx_t *ctx, size_t n, void **out_ptr);

/* Register an existing malloc- or mmap-backed host range, as
 * cuMemHostRegister(ptr, n, 0).
 *   - RM creates an NV01_MEMORY_SYSTEM_OS_DESCRIPTOR over the page-covered CPU
 *     VA range.  mc does not allocate or map the memory.
 *   - UVM maps external ranges at the CPU VAs, so GPU VA == CPU VA.
 *   - A registration whose first or last page is shared with another one reuses
 *     that page's UVM range; the range lives until its last user goes.
 *
 * `flags` takes MC_HOST_REGISTER_* (numbered as CU_MEMHOSTREGISTER_*), or 0.
 * PORTABLE and DEVICEMAP change nothing: every registration is mapped on the
 * context's GPU, and libmc has no portable memory.  MC_EINVAL for a bit no flag
 * names, for IOMEMORY (RM refuses ordinary memory as NV_ERR_INVALID_FLAGS), and
 * for a range RM refuses as NV_ERR_INVALID_ADDRESS: a read-only or inaccessible
 * mapping, or a read-only file mapping.  READ_ONLY is MC_EUNSUPPORTED while the
 * device lacks CU_DEVICE_ATTRIBUTE_READ_ONLY_HOST_REGISTER_SUPPORTED.
 * MC_EHOST_MEMORY_ALREADY_REGISTERED when `ptr` is the base of an allocation
 * this context already holds (measured for a registered one; libmc answers the
 * same for its other kinds).  A range another context registered is not
 * checked.
 *
 * After MC_OK, pass `ptr` to mc_memcpy like a pointer from mc_malloc_host.  The
 * caller still owns the storage, and frees it (free(3) or munmap(2)) only after
 * mc_host_unregister has returned. */
#define MC_HOST_REGISTER_PORTABLE 0x1u
#define MC_HOST_REGISTER_DEVICEMAP 0x2u
#define MC_HOST_REGISTER_IOMEMORY 0x4u
#define MC_HOST_REGISTER_READ_ONLY 0x8u
MC_API mc_status_t mc_host_register(mc_ctx_t *ctx, void *ptr, size_t n, unsigned flags);

/* Unregister a pointer previously passed to mc_host_register.  As
 * cuMemHostUnregister: MC_EINVAL on NULL and for a pointer inside an
 * allocation, MC_EHOST_MEMORY_NOT_REGISTERED for one no allocation holds.
 * MC_EINTERNAL for a pointer an mc_malloc_* call returned.
 * Does not free(3) or munmap(2) the user's storage. */
MC_API mc_status_t mc_host_unregister(mc_ctx_t *ctx, void *ptr);

/* Host-memory flags, numbered as CU_MEMHOSTALLOC_*. */
#define MC_HOST_DEVICEMAP 0x2u
#define MC_HOST_WRITECOMBINED 0x4u

/* The flags of the host memory containing `ptr`, as cuMemHostGetFlags:
 * MC_HOST_DEVICEMAP for every mc_malloc_host, mc_malloc_host_wc,
 * mc_host_register and mc_malloc_managed pointer, with MC_HOST_WRITECOMBINED
 * for mc_malloc_host_wc.  libmc has no portable memory: every pointer is the
 * context's.  MC_EINVAL for device memory and unknown pointers. */
MC_API mc_status_t mc_host_get_flags(mc_ctx_t *ctx, const void *ptr, unsigned *flags);

/* Free a pointer that an mc_malloc_* call returned, or that mc_host_register
 * was given to unregister.  It accepts every kind the allocation table holds:
 * pool pieces, managed memory and registered memory, where
 * cuMemFree takes only cuMemAlloc's.  As cuMemFree (memory/mem_edges): NULL
 * is MC_OK, and a pointer libmc does not know, one inside an allocation or
 * one already freed is MC_EINVAL.  MC_EINVAL for a NULL context.
 *
 * Like cuMemFree, it first waits for the context's queued work.  If that wait
 * fails, its status is returned and the allocation kept; free it again once
 * the stream is synchronized.  Memory from mc_malloc_async or a pool is freed
 * at once, without that wait, as cuMemFree frees a stream-ordered pointer:
 * work still queued on it is the caller's to finish first, or free it with
 * mc_free_async, which orders the free in its stream. */
MC_API mc_status_t mc_free(mc_ctx_t *ctx, void *p);

/* Synchronous copy of `n` bytes from `src` to `dst`, returning once it has
 * finished, on the context's default stream.  Both pointers must point into
 * allocations from mc_malloc_* or mc_host_register on this context, anywhere
 * inside them, with `n` bytes left in the allocation.  The host writes the
 * channel's methods, advances USERD GPPut and rings the doorbell, as libcuda.
 *
 *   MC_EINVAL       — n == 0 or n above 4 GiB - 1; a pointer in no allocation;
 *                     or a run past the buffer.
 *   MC_EINTERNAL    — no host channel is up, or the methods overflow a segment.
 *   MC_EILLEGAL_ADDRESS, MC_ELAUNCH_FAILED — the ring wait fails: the GPU
 *                     reported an error and tore the channel down (mc_types.h).
 *
 * Never MC_ETIMEOUT: a copy has no time limit. */
MC_API mc_status_t mc_memcpy(mc_ctx_t *ctx, const void *dst, const void *src, size_t n);

/* The GPU VA backing a pointer returned by mc_malloc_* or registered with
 * mc_host_register, as cuMemHostGetDevicePointer: host memory has GPU VA ==
 * CPU VA (Paper F1), and a device pointer is its own GPU VA.
 *
 * `flags` must be 0, as cuMemHostGetDevicePointer's: MC_EINVAL otherwise.  A
 * pointer of any context in the process is answered, as libcuda answers it
 * (memory/mem_claims_host, `other-ctx` and `other-device`).
 *
 * Stores the GPU VA in *out_gpu_va.  MC_EINVAL for a NULL argument, or for a
 * `user_ptr` that mc_malloc_* did not return (unknown pointer),
 * with *out_gpu_va zero. */
MC_API mc_status_t mc_gpu_va(mc_ctx_t *ctx, const void *user_ptr, unsigned flags,
                             uint64_t *out_gpu_va);

/* The allocation containing `ptr`, as cuMemGetAddressRange reports it: its
 * base (the pointer mc_malloc_* returned, or the one mc_host_register was
 * given) and the size the caller asked for, not the rounded size behind it.
 * `ptr` may point anywhere inside.  Either output may be NULL.  MC_ENOTFOUND,
 * with both outputs zeroed, when no live allocation on this context
 * contains `ptr`; MC_EINVAL for a NULL context. */
MC_API mc_status_t mc_mem_get_address_range(mc_ctx_t *ctx, const void *ptr, void **base,
                                            size_t *size);

/* Free and total device memory this process may use, in bytes, as
 * cuMemGetInfo reports them: the driver's heap figures, bounded by the
 * card's dmem cgroup limit.  Read fresh on every call.  Where libcuda reads
 * only the nearest cgroup with a dmem.max, this takes the tightest limit over
 * the process's cgroup and all its ancestors, since the kernel enforces every
 * one of them. */
MC_API mc_status_t mc_mem_get_info(mc_ctx_t *ctx, size_t *free_bytes, size_t *total_bytes);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_MEM_H */
