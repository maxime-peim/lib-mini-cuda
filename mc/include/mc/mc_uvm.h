/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Managed memory: the advice hints, prefetch and discard, and the range queries
 * that read the advice back.  Works on mc_malloc_managed memory.
 */
#ifndef MC_UVM_H
#define MC_UVM_H

#include <mc/mc_types.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Managed-memory advice ────────────────────────────────────────────────
 *
 * Hints to UVM about how mc_malloc_managed memory is used, as cuMemAdvise
 * gives them, and the range queries that read them back.  Every enum is
 * numbered as CUDA's, so code from the driver API keeps its constants. */

/* What to advise, numbered as CUmem_advise. */
typedef enum {
    MC_MEM_ADVISE_SET_READ_MOSTLY = 1,
    MC_MEM_ADVISE_UNSET_READ_MOSTLY = 2,
    MC_MEM_ADVISE_SET_PREFERRED_LOCATION = 3,
    MC_MEM_ADVISE_UNSET_PREFERRED_LOCATION = 4,
    MC_MEM_ADVISE_SET_ACCESSED_BY = 5,
    MC_MEM_ADVISE_UNSET_ACCESSED_BY = 6,
} mc_mem_advise_t;

/* Where, numbered as CUmemLocationType. */
typedef enum {
    MC_MEM_LOCATION_TYPE_INVALID = 0,
    MC_MEM_LOCATION_TYPE_DEVICE = 1,            /* id: the context's device index */
    MC_MEM_LOCATION_TYPE_HOST = 2,              /* id ignored */
    MC_MEM_LOCATION_TYPE_HOST_NUMA = 3,         /* id: a host NUMA node */
    MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT = 4, /* id ignored */
} mc_mem_location_type_t;

/* Laid out as CUmemLocation. */
typedef struct {
    mc_mem_location_type_t type;
    int id;
} mc_mem_location_t;

/* Advise UVM about the managed memory [ptr, ptr + n), as cuMemAdvise, over
 * every host page the range touches; pieces sharing a page share its advice.
 * One UVM call per advice, repeated or not, as libcuda makes it.
 *
 * MC_EINVAL, with no call made, for n == 0, an unknown advice or location
 * type, memory libmc allocated that is not managed, or a range past the end
 * of its allocation.  A pointer libmc does not know goes to UVM, which
 * refuses it.  As libcuda answers on 615.71.09 (libcuda-research, memory/mem_advise):
 *   - read-mostly ignores the location, but for a host NUMA node;
 *   - a preferred location is the context's device or the host, and its
 *     unset ignores the device;
 *   - accessed-by takes the context's device or the host, set or unset;
 *   - a host NUMA node (HOST_NUMA, HOST_NUMA_CURRENT) is accepted but does
 *     nothing for read-mostly and the preferred location, and is refused for
 *     accessed-by. */
MC_API mc_status_t mc_mem_advise(mc_ctx_t *ctx, const void *ptr, size_t n, mc_mem_advise_t advice,
                                 mc_mem_location_t location);

/* Migrate the managed memory [ptr, ptr + n) to `location`, ordered on
 * `stream` (NULL: the default stream) as cuMemPrefetchAsync orders it: after
 * the work queued before it, and complete when mc_stream_synchronize or
 * mc_stream_query says the stream is.  Work queued after it does not wait
 * for it: UVM holds an access to pages still in flight until they land.
 *
 * On a stream with nothing outstanding the migration is asked for at once;
 * otherwise the context's prefetch worker (mc.h, Threads) asks for it once the
 * earlier work has retired, as libcuda's thread does.  The location is
 * the context's device, the host (the calling thread's NUMA node), a host
 * NUMA node, or the calling thread's node; it is recorded for the range
 * queries.  MC_EDEVICE for another device (libcuda's INVALID_DEVICE, where
 * its batch call returns INVALID_VALUE); MC_EINVAL for an invalid location
 * type, a stream of another context, and as mc_mem_advise refuses a range.  As libcuda, a
 * migration UVM refuses (an unknown pointer) is not an error: it is logged,
 * and the stream does not wait for it. */
MC_API mc_status_t mc_mem_prefetch(mc_ctx_t *ctx, const void *ptr, size_t n,
                                   mc_mem_location_t location, mc_stream_t *stream);

/* Prefetch `count` managed ranges [ptrs[i], ptrs[i] + sizes[i]), ordered on
 * `stream` as one prefetch, as cuMemPrefetchBatchAsync: one migration per
 * range, in the order given, the batch complete when the last is.
 * locations[k] applies to the ranges from location_starts[k] up to the next
 * start; the first start is 0, the starts do not decrease and each is below
 * `count`, and of several locations with the same start the first applies,
 * as libcuda's.  Every range and location is checked, as mc_mem_prefetch checks
 * them, before any is migrated: MC_EINVAL for count == 0, no location or
 * more locations than ranges, bad starts, or any range or location
 * mc_mem_prefetch refuses, as for another device here.  `flags` is reserved
 * and must be 0, as libcuda's: MC_EINVAL otherwise.  The NULL stream and
 * MC_STREAM_LEGACY are refused with MC_EINVAL, as libcuda refuses them;
 * MC_STREAM_PER_THREAD is accepted. */
MC_API mc_status_t mc_mem_prefetch_batch(mc_ctx_t *ctx, const void *const *ptrs,
                                         const size_t *sizes, size_t count,
                                         const mc_mem_location_t *locations,
                                         const size_t *location_starts, size_t location_count,
                                         unsigned long long flags, mc_stream_t *stream);

/* Discard `count` managed ranges, ordered on `stream`, as
 * cuMemDiscardBatchAsync: their contents need not be kept, and read back
 * indeterminate until written.  Only the pages a range wholly covers are
 * discarded (UVM_DISCARD with UNMAP, one per range), so a write lands.  On
 * a busy stream the discards are made once the stream's earlier work and
 * prefetches have completed; unlike libcuda's, mc_stream_synchronize waits
 * for them.  Ranges and `flags` are checked as mc_mem_prefetch_batch checks
 * them. */
MC_API mc_status_t mc_mem_discard_batch(mc_ctx_t *ctx, const void *const *ptrs, const size_t *sizes,
                                        size_t count, unsigned long long flags,
                                        mc_stream_t *stream);

/* Discard the ranges, then prefetch them, as
 * cuMemDiscardAndPrefetchBatchAsync: every discard (without UNMAP), then
 * every migration, as one batch.  Arguments as mc_mem_prefetch_batch. */
MC_API mc_status_t mc_mem_discard_and_prefetch_batch(mc_ctx_t *ctx, const void *const *ptrs,
                                                     const size_t *sizes, size_t count,
                                                     const mc_mem_location_t *locations,
                                                     const size_t *location_starts,
                                                     size_t location_count,
                                                     unsigned long long flags, mc_stream_t *stream);

/* What a range query reads, numbered as CUmem_range_attribute.  Each is an
 * int: a device index, -1 for the host or -2 for none, a location type, or
 * 0 and 1.  ACCESSED_BY fills an array of them: the device, then the host,
 * then -2. */
typedef enum {
    MC_MEM_RANGE_ATTR_READ_MOSTLY = 1,                 /* 1 if every page is */
    MC_MEM_RANGE_ATTR_PREFERRED_LOCATION = 2,          /* only if every page shares it */
    MC_MEM_RANGE_ATTR_ACCESSED_BY = 3,                 /* only those every page has */
    MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION = 4,      /* as PREFERRED_LOCATION */
    MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_TYPE = 5,     /* mc_mem_location_type_t */
    MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_ID = 6,       /* as PREFERRED_LOCATION */
    MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE = 7, /* as given to mc_mem_prefetch */
    MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_ID = 8,   /* as given; -1 for the host */
} mc_mem_range_attr_t;

/* One attribute of the managed memory [ptr, ptr + n), as
 * cuMemRangeGetAttribute, from libmc's own record of the advice: no driver
 * call.  `data_size` is 4, or for ACCESSED_BY a multiple of 4 that sets how
 * many entries are written.  A pointer libmc does not know reads as memory
 * with no advice.  MC_EINVAL for n == 0, a wrong size, an unknown attribute,
 * memory that is not managed, or a range past the end of its allocation. */
MC_API mc_status_t mc_mem_range_get_attribute(mc_ctx_t *ctx, void *data, size_t data_size,
                                              mc_mem_range_attr_t attr, const void *ptr, size_t n);

/* Several attributes at once, as cuMemRangeGetAttributes, written in order
 * into data[i] under the rules above; the first refusal returns, with the
 * attributes before it already written. */
MC_API mc_status_t mc_mem_range_get_attributes(mc_ctx_t *ctx, void **data, const size_t *data_sizes,
                                               const mc_mem_range_attr_t *attrs, size_t count,
                                               const void *ptr, size_t n);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_UVM_H */
