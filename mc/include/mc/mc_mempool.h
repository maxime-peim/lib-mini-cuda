/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Stream-ordered allocation (cuMemAllocAsync) and the memory pools behind it:
 * the device's pool, pool attributes, creation, sharing across processes.
 */
#ifndef MC_MEMPOOL_H
#define MC_MEMPOOL_H

#include <mc/mc_types.h>
#include <mc/mc_uvm.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The device's stream-ordered pool, as cuMemGetDefaultMemPool: made on first
 * use, as one UVM range of twice the device's memory that 32 MiB chunks of
 * vidmem fill as it grows.  MC_EALLOC when the device's heap query gives no
 * size for it or the pool cannot be made; *out_pool is NULL on failure.
 */
typedef struct mc_mem_pool mc_mem_pool_t;
MC_API mc_status_t mc_device_mem_pool(mc_ctx_t *ctx, mc_mem_pool_t **out_pool);

/* Device memory from the pool, ordered on `stream` (NULL: the default stream),
 * as cuMemAllocAsync: usable by work queued on the stream after the call.
 * Placed first fit in 512-byte units, over memory the pool holds that the stream
 * may reuse, else at the pool's end, which grows by whole chunks.  Free with
 * mc_free_async.  The pointer is stored in *out_ptr.  Zero bytes is MC_OK with
 * a NULL pointer, as libcuda (memory/mem_pool_reuse).  MC_EINVAL for a bad
 * stream; MC_EALLOC when the pool cannot hold it or the device pool cannot be
 * made.  *out_ptr is NULL on failure. */
MC_API mc_status_t mc_malloc_async(mc_ctx_t *ctx, size_t n, mc_stream_t *stream, void **out_ptr);

/* Free `p` in `stream`'s order, as cuMemFreeAsync.  The memory is reused at
 * once by allocations on the same stream; on another stream once that
 * stream has waited on an event recorded after the free
 * (REUSE_FOLLOW_EVENT_DEPENDENCIES), or once the free has run
 * (REUSE_ALLOW_OPPORTUNISTIC), or, when the pool cannot grow, at once, the
 * allocating stream's next work waiting for the free on the GPU
 * (REUSE_ALLOW_INTERNAL_DEPENDENCIES).  A pointer from another mc_malloc_* is freed,
 * as libcuda frees it, by the first mc_stream_synchronize of `stream` after the
 * call; another stream's synchronize leaves it.  If `stream` is destroyed
 * first, the pointer is freed by the next mc_stream_synchronize of any stream
 * once the free has run, where libcuda never frees it.  MC_EINVAL for a pointer libmc does not
 * know or has freed, and, as libcuda, for a pointer once imported with a size
 * of 0, which stays unfreed. */
MC_API mc_status_t mc_free_async(mc_ctx_t *ctx, void *p, mc_stream_t *stream);

/* A pool's attributes, numbered as CUmemPool_attribute.  The REUSE ones and
 * the identity ones (ALLOCATION_TYPE to HW_DECOMPRESS_ENABLED) are int; the
 * others uint64_t.  The release threshold (0 by default) is what the pool
 * keeps when a stream is synchronized: free chunks it can do without go back
 * to the driver.  The HIGH ones can only be set to 0, which resets them to the
 * current value.  The identity ones are read-only: a pool is pinned, on the
 * context's device, and an imported pool reports the exporter's range size as
 * MAX_POOL_SIZE, as libcuda does. */
typedef enum {
    MC_MEM_POOL_ATTR_REUSE_FOLLOW_EVENT_DEPENDENCIES = 1,
    MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC = 2,
    MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES = 3,
    MC_MEM_POOL_ATTR_RELEASE_THRESHOLD = 4,
    MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT = 5,   /* the chunks the pool holds */
    MC_MEM_POOL_ATTR_RESERVED_MEM_HIGH = 6,
    MC_MEM_POOL_ATTR_USED_MEM_CURRENT = 7,       /* the bytes asked for, of live allocations */
    MC_MEM_POOL_ATTR_USED_MEM_HIGH = 8,
    MC_MEM_POOL_ATTR_ALLOCATION_TYPE = 9,        /* int: CU_MEM_ALLOCATION_TYPE_PINNED (1) */
    MC_MEM_POOL_ATTR_EXPORT_HANDLE_TYPES = 10,   /* int: POSIX_FILE_DESCRIPTOR (1) or NONE (0) */
    MC_MEM_POOL_ATTR_LOCATION_ID = 11,           /* int: the context's CUDA ordinal */
    MC_MEM_POOL_ATTR_LOCATION_TYPE = 12,         /* int: CU_MEM_LOCATION_TYPE_DEVICE (1) */
    MC_MEM_POOL_ATTR_MAX_POOL_SIZE = 13,         /* uint64_t: max_size in 32 MiB chunks; 0: none */
    MC_MEM_POOL_ATTR_HW_DECOMPRESS_ENABLED = 14, /* int: 0, no decompression usage */
} mc_mem_pool_attr_t;

/* Read `attr` of `pool` into `value`: an int or a uint64_t, as the
 * attribute says.  MC_EINVAL for an unknown attribute. */
MC_API mc_status_t mc_mem_pool_get_attribute(mc_mem_pool_t *pool, mc_mem_pool_attr_t attr,
                                             void *value);

/* Set `attr` of `pool` from `value`, typed as for get.  MC_EINVAL for a
 * read-only attribute, or a HIGH one set to anything but 0. */
MC_API mc_status_t mc_mem_pool_set_attribute(mc_mem_pool_t *pool, mc_mem_pool_attr_t attr,
                                             const void *value);

/* Release free chunks at the pool's end while it still keeps at least
 * `keep` bytes, as cuMemPoolTrimTo.  A chunk holding a free whose stream has
 * not been synchronized since is kept, as libcuda keeps it. */
MC_API mc_status_t mc_mem_pool_trim_to(mc_mem_pool_t *pool, size_t keep);

/* How a created pool's memory may be shared, as CUmemAllocationHandleType. */
typedef enum {
    MC_MEM_HANDLE_NONE = 0,
    MC_MEM_HANDLE_POSIX_FD = 1, /* mc_mem_pool_export gives a file descriptor */
} mc_mem_handle_type_t;

/* A created pool's properties, as CUmemPoolProps for the context's device:
 * its memory is the device's, pinned.  With max_size 0 the pool's range is
 * twice the device's memory; otherwise twice max_size, and the pool never
 * holds more than max_size. */
typedef struct {
    mc_mem_handle_type_t handle_types;
    size_t max_size;
} mc_mem_pool_props_t;

/* A pool of the context's device, as cuMemPoolCreate: one UVM range, no
 * memory until its first allocation, the attributes of the device's pool
 * (threshold 0, every reuse allowed).  MC_EINVAL for a bad argument, MC_EALLOC
 * when the pool cannot be made; *out_pool is NULL on failure. */
MC_API mc_status_t mc_mem_pool_create(mc_ctx_t *ctx, const mc_mem_pool_props_t *props,
                                      mc_mem_pool_t **out_pool);

/* Destroy a created or imported pool, as cuMemPoolDestroy.  Its free memory
 * goes back to the driver at once; while it has allocations, the pool goes
 * when the last is freed, at the stream synchronize that sees the free run.
 * If it was the current pool, the device's pool becomes current.  MC_EINVAL
 * for the device's pool, and for an imported pool while one of its imported
 * pointers is held, as libcuda's. */
MC_API mc_status_t mc_mem_pool_destroy(mc_mem_pool_t *pool);

/* mc_malloc_async from `pool`, as cuMemAllocFromPoolAsync.  Zero bytes is
 * MC_OK with a NULL pointer, as libcuda.  MC_EINVAL for a NULL, imported or
 * destroyed pool, or a bad stream; MC_EALLOC for n above the pool's size, as
 * libcuda's OUT_OF_MEMORY, and when the pool cannot hold the request (logged).
 * `stream` may be another context's, as libcuda allocates from another
 * device's pool; free such a piece on a stream of the pool's context, whose
 * synchronize settles it.  The pointer is stored in *out_ptr, which is NULL
 * on failure. */
MC_API mc_status_t mc_malloc_from_pool_async(mc_mem_pool_t *pool, size_t n, mc_stream_t *stream,
                                             void **out_ptr);

/* The pool mc_malloc_async takes from, as cuMemGetMemPool: the device's own
 * until mc_mem_pool_set_current. */
MC_API mc_status_t mc_mem_pool_current(mc_ctx_t *ctx, mc_mem_pool_t **out_pool);

/* Make `pool`, created in this context, the one mc_malloc_async takes from,
 * as cuMemSetMemPool.  MC_EINVAL for an imported or destroyed pool. */
MC_API mc_status_t mc_mem_pool_set_current(mc_ctx_t *ctx, mc_mem_pool_t *pool);

/* One location's access, laid out as CUmemAccessDesc: `flags` is
 * MC_POINTER_ACCESS_NONE, _READ or _READWRITE. */
typedef struct {
    mc_mem_location_t location;
    uint32_t flags;
} mc_mem_access_desc_t;

/* `location`'s access to `pool`, as cuMemPoolGetAccess: READWRITE for the
 * pool's own device, READWRITE or NONE for another device as it was set, NONE
 * for the host.  MC_EINVAL for a NULL pool, location or out parameter, or a
 * device ordinal that names no device, leaving *out_flags as it was
 * (memory/mem_edges, mem_pool_peer). */
MC_API mc_status_t mc_mem_pool_get_access(const mc_mem_pool_t *pool,
                                          const mc_mem_location_t *location, uint32_t *out_flags);

/* Set the access of `count` locations to `pool`, as cuMemPoolSetAccess
 * (memory/mem_pool_peer).  Every descriptor is checked before any applies, and
 * a refused one leaves every access as it was: MC_EUNSUPPORTED for the host or
 * for READ, MC_EDEVICE for an ordinal that names no device or for NONE on the
 * pool's own device, MC_EINVAL for a NULL `descs` or any other flags value.
 * Then they apply in order.  The pool's own device always has READWRITE.
 * READWRITE for another device maps the pool's chunks for it, now and as the
 * pool grows; NONE unmaps them.  Peer access between the two GPUs is held while
 * any pool grants it.  count 0 is MC_OK.  MC_EIOCTL when RM or UVM refuses. */
MC_API mc_status_t mc_mem_pool_set_access(mc_mem_pool_t *pool, const mc_mem_access_desc_t *descs,
                                          size_t count);

/* A file descriptor another process passes to mc_mem_pool_import, as
 * cuMemPoolExportToShareableHandle with a POSIX descriptor; the caller
 * closes it.  MC_EINVAL for a pool created without MC_MEM_HANDLE_POSIX_FD,
 * or an imported one.  `flags` must be 0, as cuMemPoolExportToShareableHandle's:
 * MC_EINVAL otherwise. */
MC_API mc_status_t mc_mem_pool_export(mc_mem_pool_t *pool, unsigned flags, int *fd);

/* The pool another process exported as `fd`, as
 * cuMemPoolImportFromShareableHandle.  It holds no memory until
 * mc_mem_pool_import_pointer.  `fd` stays the caller's.  MC_EINVAL for a
 * descriptor that is not a pool's export (logged), MC_EIOCTL when RM cannot
 * read it, MC_EALLOC when the pool cannot be made; *out_pool is NULL on
 * failure.  `flags` must be 0, as cuMemPoolImportFromShareableHandle's:
 * MC_EINVAL otherwise. */
MC_API mc_status_t mc_mem_pool_import(mc_ctx_t *ctx, int fd, unsigned flags,
                                      mc_mem_pool_t **out_pool);

/* What mc_mem_pool_import_pointer needs, as CUmemPoolPtrExportData.  Its 64
 * bytes are eight native-endian 64-bit words, which the library reads and writes
 * with memcpy:
 *   [0] the pool's pid    [1] its serial    [2] its uid
 *   [3] the piece's offset from the pool's base
 *   [4] the size asked for
 *   [5] the block id of the piece's last chunk, plus one
 *   [6], [7] zero
 * The field is a byte array, as the struct was before, so its alignment stays 1:
 * a uint64_t array would raise it to 8. */
typedef struct {
    uint8_t reserved[64]; /* eight 64-bit words, laid out as above */
} mc_mem_pool_ptr_export_t;

/* Describe `p`, an allocation of a pool that can be exported, for another
 * process, as cuMemPoolExportPointer.  MC_EINVAL for any other pointer, for a
 * pool created without MC_MEM_HANDLE_POSIX_FD, and for an imported pool. */
MC_API mc_status_t mc_mem_pool_export_pointer(mc_ctx_t *ctx, void *p,
                                              mc_mem_pool_ptr_export_t *out);

/* The exporter's allocation in `pool`, imported with mc_mem_pool_import, as
 * cuMemPoolImportPointer: at the same offset in the pool.  Free it with
 * mc_free_async before the exporter frees it.  MC_EINVAL when `data` is not of
 * this pool or reaches past the exporter's chunks.  A size of 0 is
 * MC_EILLEGAL_STATE while the same pointer's import stands and MC_EUNSUPPORTED
 * unless another import holds its chunk.  MC_EALLOC when no slot can be
 * taken, MC_EIOCTL when RM refuses the import; *out_ptr is NULL on failure.
 *
 * Known limit: the import passes every chunk of the piece to one RM import, and
 * RM takes at most 128 objects per import (NV0000_CTRL_OS_UNIX_IMPORT_OBJECTS_
 * TO_FD_MAX_OBJECTS).  libmc does not claim more than that. */
MC_API mc_status_t mc_mem_pool_import_pointer(mc_mem_pool_t *pool,
                                              const mc_mem_pool_ptr_export_t *data, void **out_ptr);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_MEMPOOL_H */
