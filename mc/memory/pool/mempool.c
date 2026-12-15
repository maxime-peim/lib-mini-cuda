/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/pool/mempool.c — the core of stream-ordered memory pools: the device's
 * default pool (cuMemGetDefaultMemPool), created pools (cuMemPoolCreate) and pools
 * imported from another process; their reservations, chunks and the mapping and
 * growth of those chunks, peer access, attributes, trim and release, and teardown.
 * Which stream may reuse a freed piece, and when, is stream/pool.c's
 * (mc_malloc_async, mc_free_async, the pending and later lists' rules); this file
 * keeps the lists and the bitmap that rule reads.  The free markers are in
 * stream/mempool_marks.c and the export and import in mempool_share.c.
 *
 * The model.  A pool is one UVM external range, created with the pool and
 * sized by it: twice the device's memory, or twice maxSize, rounded up to a
 * chunk.  The range is backed by 32 MiB chunks of vidmem, each one RM
 * allocation mapped at its offset in the range as the pool grows; a chunk not
 * yet made has no memory behind it, and a pool with a maxSize never maps more
 * than that.  Ranges are packed into reservations of PROT_NONE address space
 * (ctx->mempool_reservations), so a pool takes the reservation's room, not a
 * reservation of its own; a range no reservation has room for goes in the
 * first device window, libcuda's oldest reservation, after its last occupied
 * slot.
 *
 * Allocation state is `used`, one bit per 512-byte unit of the chunks, set
 * while a piece holds the unit; a piece takes the first run of clear units
 * that fits.  mc__mempool_fini is the only full teardown: it frees every pool,
 * its chunks and its range.
 *
 * Measured on an A2 with driver 615.71.09 (libcuda-research
 * reverse/parity/cards/memory/cuMemAllocAsync.md, cuMemFreeAsync.md and
 * cuMemPoolSetAttribute.md, and the probes in reverse/parity/probes/memory):
 *   - a pool's range is 2x the device memory (2x maxSize when one is set),
 *     rounded up to 32 MiB; ranges are placed after the last range of the
 *     newest reservation that has room for them, in a reservation of their size
 *     rounded up to 512 MiB, the first at 0x320000000
 *     (probes/memory/mem_pool and mem_pool_more).  An older reservation's room
 *     is not reused, and neither an exact fit nor a hole was measured
 *     (probes/memory/mem_pool and mem_pool_more).  A range no reservation has
 *     room for goes in the first device window, after its last occupied slot,
 *     before a new reservation is made (probes/memory/mem_pool_edges).  A
 *     reservation is unmapped with its last range;
 *   - chunks are appended at the range's end as it grows: every RM allocation,
 *     then every mapping.  A pool with a maxSize allocates chunks until the next
 *     would pass it, then frees them; the pool grows only by what the free run
 *     at its end lacks;
 *   - allocations are first fit in 512-byte units and may span chunks;
 *   - a stream synchronize releases the free chunks at the end of each pool
 *     while what remains is at least its release threshold, 0 by default
 *     (cuMemPoolSetAttribute card); a trim the same, down to what it keeps
 *     (cuMemAllocAsync card: a trim to 1 MiB keeps one 32 MiB chunk,
 *     probes/memory/mem_pool_reuse);
 *   - a destroy releases the free chunks and the range; with allocations live
 *     it makes no call, and the pool goes at the synchronize that releases its
 *     last chunk;
 *   - "used" counts the bytes asked for, "reserved" the chunks.
 *
 * libmc's own choices, not measured: the bitmap and the pending and later lists
 * and their starting capacities; a pool's uid, which libmc takes from the
 * monotonic clock and the importer only compares with the exporter's.
 *
 * libcuda's first stream-ordered allocation or free also makes a 2 MiB
 * system-memory object whose use is not known; libmc makes one too, the free
 * marker block (mempool_marks.c).
 */

#include "memory/pool/mempool.h"

#include "base/bits.h"
#include "base/log.h"
#include "base/table.h"
#include "context/context.h"
#include "driver/devnode.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/acquire.h"
#include "gpu/init.h"
#include "gpu/vaspace.h"
#include "hal/methods.h"
#include "memory/alloc.h"
#include "memory/block.h"
#include "memory/pool/mempool_state.h"
#include "memory/ptr_index.h"

#include <mc/mc.h>

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* A chunk's memory block id.  libcuda's export names the id after it, so
 * that one is taken too and no other block has it. */
uint64_t mc__mempool_new_chunk_id(void) {
    uint64_t id = mc__next_id();

    (void)mc__next_id();
    return id;
}

uint32_t mc__mempool_units(const mc_mem_pool_t *pool) {
    return pool->chunks * MC_POOL_CHUNK_UNITS;
}

static NvU64 reserved_of(const mc_mem_pool_t *pool) {
    NvU64 n = 0;

    for (uint32_t c = 0; c < pool->chunks; c++) {
        n += pool->h_chunk[c] != 0 ? MC_POOL_CHUNK_BYTES : 0;
    }

    return n;
}

static NvU64 round_up(NvU64 v, NvU64 to) {
    return (v + to - 1) & ~(to - 1);
}

/* Where a range of `size` goes: after the last range of the newest
 * reservation if it fits there, else in a new reservation after it.  An
 * older reservation's room is not used: libcuda put a 128 MiB range in the
 * newest one though the first had 160 MiB free.  The first device window is
 * libcuda's oldest reservation, made with the context: a range no pool
 * reservation has room for goes there, after its last occupied slot, before
 * a new reservation is made (probes/memory/mem_pool_edges, `place/`); *out
 * is then nullptr. */
static NvU64 place_range(mc_ctx_t *ctx, NvU64 size, struct mc_mempool_reservation **out) {
    struct mc_mempool_reservation **link = &ctx->mempool_reservations;
    struct mc_mempool_reservation *r = nullptr;
    struct mc_mempool_reservation *fit = nullptr;
    /* The first reservation goes after the VA pool, rounded up to a reservation
     * boundary: libcuda's first pool sits at 0x420000000 on the A2, the round-up of
     * its stream-alias region's end, 0x400200000 (libcuda-research's mem_pool capture).
     * A hint inside the pool would be refused. */
    NvU64 hint = round_up(mc__va_pool_end(), MC_POOL_RESERVE_ROUND);

    /* After the last range of the newest reservation with room for it, as
     * libcuda places it (probes/memory/mem_pool and mem_pool_more in
     * libcuda-research).  Neither an exact fit nor a hole before a
     * reservation's last range was measured; the hole is not reused. */
    while (*link != nullptr) {
        r = *link;
        link = &r->next;
        if (round_up(r->end, MC_POOL_CHUNK_BYTES) + size <= r->base + r->size) {
            fit = r;
        }
    }

    if (fit != nullptr) {
        NvU64 at = round_up(fit->end, MC_POOL_CHUNK_BYTES);

        fit->end = at + size;
        fit->ranges++;
        *out = fit;
        return at;
    }

    *out = nullptr;
    NvU64 at = mc__block_window_take(ctx, size);

    if (at != 0) {
        return at;
    }

    if (r != nullptr) {
        hint = r->base + r->size;
    }

    r = calloc(1, sizeof(*r));
    if (r == nullptr) {
        return 0;
    }

    r->size = round_up(size, MC_POOL_RESERVE_ROUND);
    r->base = mc__va_window_reserve(r->size, hint, MC_POOL_CHUNK_BYTES);
    if (r->base == 0) {
        free(r);
        return 0;
    }

    r->end = r->base + size;
    r->ranges = 1;
    *link = r;
    *out = r;
    return r->base;
}

/* Where the last range of `res` still in use ends, `gone`'s left out. */
static NvU64 live_end(const mc_ctx_t *ctx, const struct mc_mempool_reservation *res,
                      const mc_mem_pool_t *gone) {
    const mc_mem_pool_t *p = ctx->mempool;
    NvU64 end = res->base;

    if (p != nullptr && p != gone && p->res == res) {
        end = p->base + p->size;
    }

    for (p = ctx->mempools; p != nullptr; p = p->next) {
        if (p != gone && p->res == res && p->base + p->size > end) {
            end = p->base + p->size;
        }
    }

    return end;
}

/* Give back `pool`'s range: a reservation's room after its last range grows
 * again, as libcuda places the next range there; the reservation goes with
 * its last range. */
static void release_range(mc_ctx_t *ctx, const mc_mem_pool_t *pool) {
    struct mc_mempool_reservation *res = pool->res;

    if (res == nullptr) {
        mc__block_window_give(ctx, pool->base, pool->size);
        return;
    }

    if (--res->ranges > 0) {
        if (pool->base + pool->size == res->end) {
            res->end = live_end(ctx, res, pool);
        }

        return;
    }

    for (struct mc_mempool_reservation **link = &ctx->mempool_reservations; *link != nullptr;
         link = &(*link)->next) {
        if (*link == res) {
            *link = res->next;
            break;
        }
    }

    mc__va_window_release(res->base, res->size);
    free(res);
}

/* A pool over a new range of `size`, which may hold `limit` chunks. */
mc_mem_pool_t *mc__mempool_new(mc_ctx_t *ctx, NvU64 size, uint32_t limit) {
    mc_mem_pool_t *pool = calloc(1, sizeof(*pool));

    if (pool == nullptr) {
        return nullptr;
    }

    pool->ctx = ctx;
    pool->size = size;
    pool->max_chunks = (uint32_t)(size / MC_POOL_CHUNK_BYTES);
    pool->chunk_limit = limit != 0 && limit < pool->max_chunks ? limit : pool->max_chunks;
    /* libcuda's defaults: the three reuse policies on, and a release threshold
     * of 0 (cards/memory/cuMemPoolSetAttribute.md, "policies"). */
    pool->reuse_events = true;
    pool->reuse_opportunistic = true;
    pool->reuse_internal = true;
    pool->export_fd = -1;
    pool->h_chunk = calloc(pool->max_chunks, sizeof(*pool->h_chunk));
    pool->chunk_id = calloc(pool->max_chunks, sizeof(*pool->chunk_id));
    pool->base = pool->h_chunk != nullptr && pool->chunk_id != nullptr
                     ? place_range(ctx, size, &pool->res)
                     : 0;
    if (pool->base == 0) {
        free(pool->h_chunk);
        free(pool->chunk_id);
        free(pool);
        return nullptr;
    }

    if (mc__uvm_create_external_range_at(ctx->uvm_fd, pool->base, pool->size, "pool") != NV_OK) {
        release_range(ctx, pool);
        free(pool->h_chunk);
        free(pool->chunk_id);
        free(pool);
        return nullptr;
    }

    return pool;
}

/* The device's memory, asked once. */
/* A new pool's serial: libcuda numbers the pools the process makes, every
 * device's together, from 1 (cuMemPoolExportPointer/device-1). */
static uint64_t next_serial(void) {
    static atomic_uint_fast64_t made;

    return atomic_fetch_add_explicit(&made, 1, memory_order_relaxed) + 1;
}

static NvU64 fb_heap(mc_ctx_t *ctx) {
    NvU64 heap_free = 0;
    NvU64 heap_size = 0;

    if (ctx->fb_heap_size == 0 && mc__rm_fb_heap(ctx->ctl_fd, ctx->h_client, ctx->h_subdevice,
                                                 &heap_free, &heap_size) == NV_OK) {
        ctx->fb_heap_size = heap_size;
    }

    return ctx->fb_heap_size;
}

mc_status_t mc_device_mem_pool(mc_ctx_t *ctx, mc_mem_pool_t **out_pool) {
    MC_CTX_REQUIRED(ctx);
    NvU64 heap;

    if (out_pool == nullptr) {
        return MC_EINVAL;
    }

    *out_pool = nullptr;

    if (ctx->mempool != nullptr) {
        *out_pool = ctx->mempool;
        return MC_OK;
    }

    /* Asked because libcuda asks it; the answer is not needed. */
    if (!ctx->memacct_asked) {
        NvU32 impl;

        (void)mc__rm_memacct_impl(ctx->ctl_fd, ctx->h_client, &impl);
        ctx->memacct_asked = true;
    }

    heap = fb_heap(ctx);
    ctx->mempool =
        heap != 0 ? mc__mempool_new(ctx, round_up(2 * heap, MC_POOL_CHUNK_BYTES), 0) : nullptr;
    if (ctx->mempool == nullptr) {
        return MC_EALLOC;
    }

    ctx->mempool->serial = next_serial();
    *out_pool = ctx->mempool;
    return MC_OK;
}

static uint64_t now_ns(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ULL + (uint64_t)t.tv_nsec;
}

mc_status_t mc_mem_pool_create(mc_ctx_t *ctx, const mc_mem_pool_props_t *props,
                               mc_mem_pool_t **out_pool) {
    MC_CTX_REQUIRED(ctx);
    mc_mem_pool_t *pool;
    NvU64 size;

    if (out_pool == nullptr) {
        return MC_EINVAL;
    }

    *out_pool = nullptr;

    if (props == nullptr || (props->handle_types != MC_MEM_HANDLE_NONE &&
                             props->handle_types != MC_MEM_HANDLE_POSIX_FD)) {
        return MC_EINVAL;
    }

    /* libcuda rounds max_size up to whole chunks: 80 MiB is a 192 MiB range
     * (probes/memory/mem_pool_edges). */
    size = props->max_size != 0 ? 2 * round_up(props->max_size, MC_POOL_CHUNK_BYTES)
                                : 2 * fb_heap(ctx);
    if (size == 0) {
        return MC_EALLOC;
    }

    pool = mc__mempool_new(ctx, round_up(size, MC_POOL_CHUNK_BYTES),
                           (uint32_t)((NvU64)props->max_size / MC_POOL_CHUNK_BYTES));
    if (pool == nullptr) {
        return MC_EALLOC;
    }

    pool->shareable = props->handle_types == MC_MEM_HANDLE_POSIX_FD;
    /* MAX_POOL_SIZE reads back rounded up to whole chunks: 80 MiB reads 96 MiB
     * (probes/memory/mem_claims_pool, max-80MiB). */
    pool->max_size = round_up(props->max_size, MC_POOL_CHUNK_BYTES);
    pool->pid = (uint64_t)getpid();
    pool->serial = next_serial();
    pool->uid = now_ns();
    pool->next = ctx->mempools;
    ctx->mempools = pool;
    *out_pool = pool;
    return MC_OK;
}

bool mc__mempool_add_pending(mc_mem_pool_t *pool, mc_pool_pending_t e) {
    if (pool->n_pending == (size_t)pool->cap_pending) {
        mc_pool_pending_t *grown =
            mc__table_grow(pool->pending, &pool->cap_pending, sizeof(*pool->pending), 16);
        if (grown == nullptr) {
            return false;
        }

        pool->pending = grown;
    }

    pool->pending[pool->n_pending++] = e;
    return true;
}

void mc__mempool_drop_pending(mc_mem_pool_t *pool, size_t i) {
    pool->pending[i] = pool->pending[--pool->n_pending];
}

/* The run [unit, unit + count) is taken: no pending free covers it now. */
static void take_from_pending(mc_mem_pool_t *pool, uint32_t unit, uint32_t count) {
    uint32_t end = unit + count;

    for (size_t i = pool->n_pending; i-- > 0;) {
        mc_pool_pending_t e = pool->pending[i];
        uint32_t e_end = e.unit + e.count;

        if (e_end <= unit || e.unit >= end) {
            continue;
        }

        mc__mempool_drop_pending(pool, i);
        if (e.unit < unit) {
            mc__mempool_add_pending(
                pool, (mc_pool_pending_t){e.unit, unit - e.unit, e.stream, e.ch, e.payload});
        }

        if (e_end > end) {
            mc__mempool_add_pending(
                pool, (mc_pool_pending_t){end, e_end - end, e.stream, e.ch, e.payload});
        }
    }
}

/* Room in the bitmap for `chunks` chunks, the new ones free. */
bool mc__mempool_cover(mc_mem_pool_t *pool, uint32_t chunks) {
    uint64_t *used;

    if (chunks <= pool->chunks) {
        return true;
    }

    used = realloc(pool->used, (size_t)chunks * MC_POOL_CHUNK_WORDS * sizeof(*used));
    if (used == nullptr) {
        return false;
    }

    memset(used + (size_t)pool->chunks * MC_POOL_CHUNK_WORDS, 0,
           (size_t)(chunks - pool->chunks) * MC_POOL_CHUNK_WORDS * sizeof(*used));
    pool->used = used;
    return true;
}

void mc__mempool_note_reserved(mc_mem_pool_t *pool) {
    if (reserved_of(pool) > pool->reserved_high) {
        pool->reserved_high = reserved_of(pool);
    }
}

static NvU64 chunk_va(const mc_mem_pool_t *pool, uint32_t c) {
    return pool->base + (NvU64)c * MC_POOL_CHUNK_BYTES;
}

static NV_STATUS map_chunk_for(const mc_mem_pool_t *pool, uint32_t c,
                               const NvU8 uuid[NV_UUID_LEN]) {
    mc_ctx_t *ctx = pool->ctx;

    return mc__uvm_map_external_allocation_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, uuid,
                                              pool->h_chunk[c], chunk_va(pool, c),
                                              MC_POOL_CHUNK_BYTES, 0, "pool");
}

static void unmap_chunk_for(const mc_mem_pool_t *pool, uint32_t c, const NvU8 uuid[NV_UUID_LEN]) {
    mc__uvm_unmap_buffer(pool->ctx->uvm_fd, uuid, chunk_va(pool, c), MC_POOL_CHUNK_BYTES, "pool");
}

/* Chunk `c` mapped for the pool's GPU, then each peer granted access, as
 * libcuda maps a granted pool's new chunk (mem_pool_peer, `array/grow-3`). */
static bool map_chunk_all(const mc_mem_pool_t *pool, uint32_t c) {
    int g = 0;

    if (map_chunk_for(pool, c, pool->ctx->gpu_inst_uuid) != NV_OK) {
        return false;
    }

    for (; g < MC_MAX_DEVICES; g++) {
        if (pool->peer[g] != nullptr && map_chunk_for(pool, c, pool->peer[g]->inst_uuid) != NV_OK) {
            break;
        }
    }

    if (g == MC_MAX_DEVICES) {
        return true;
    }

    while (g-- > 0) {
        if (pool->peer[g] != nullptr) {
            unmap_chunk_for(pool, c, pool->peer[g]->inst_uuid);
        }
    }

    unmap_chunk_for(pool, c, pool->ctx->gpu_inst_uuid);
    return false;
}

/* Chunk `c` unmapped from each peer, then from the pool's GPU, as libcuda
 * releases a granted pool's chunk (mem_pool_peer, `cuStreamSynchronize/peer-rw`). */
static void unmap_chunk_all(const mc_mem_pool_t *pool, uint32_t c) {
    for (int g = 0; g < MC_MAX_DEVICES; g++) {
        if (pool->peer[g] != nullptr) {
            unmap_chunk_for(pool, c, pool->peer[g]->inst_uuid);
        }
    }

    unmap_chunk_for(pool, c, pool->ctx->gpu_inst_uuid);
}

/* Map `add` more chunks at the pool's end: every RM allocation, then every
 * mapping, as libcuda grows.  Past the pool's limit, the chunks made so far
 * are freed, as libcuda frees them. */
bool mc__mempool_grow(mc_mem_pool_t *pool, uint32_t add) {
    mc_ctx_t *ctx = pool->ctx;
    uint32_t first = pool->chunks;
    uint32_t made = 0;
    uint32_t mapped = 0;

    if (first + add > pool->max_chunks || !mc__mempool_cover(pool, first + add)) {
        return false;
    }

    for (; made < add && first + made < pool->chunk_limit; made++) {
        if (mc__rm_alloc_device_block(ctx->ctl_fd, ctx->h_client, ctx->h_device,
                                      MC_POOL_CHUNK_BYTES, true,
                                      &pool->h_chunk[first + made]) != NV_OK) {
            break;
        }
    }

    for (; made == add && mapped < add; mapped++) {
        if (!map_chunk_all(pool, first + mapped)) {
            break;
        }
    }

    if (mapped == add) {
        for (uint32_t c = first; c < first + add; c++) {
            pool->chunk_id[c] = mc__mempool_new_chunk_id();
        }

        pool->chunks += add;
        mc__mempool_note_reserved(pool);
        return true;
    }

    while (mapped-- > 0) {
        unmap_chunk_all(pool, first + mapped);
    }

    while (made-- > 0) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, pool->h_chunk[first + made],
                           "pool_chunk");
        pool->h_chunk[first + made] = 0;
    }

    return false;
}

/* Record a piece of `pool` at `unit`, `count` units long, `n` bytes asked. */
void *mc__mempool_record(mc_mem_pool_t *pool, mc_alloc_t *slot, uint32_t unit, uint32_t count,
                         NvU64 n) {
    NvU64 va = pool->base + (NvU64)unit * MC_POOL_UNIT_BYTES;

    mc__bits_set_run(pool->used, unit, count);
    take_from_pending(pool, unit, count);
    *slot = (mc_alloc_t){.ptr = (void *)(uintptr_t)va,
                         .gpu_va = va,
                         .size = (NvU64)count * MC_POOL_UNIT_BYTES,
                         .requested = n,
                         .kind = MC_ALLOC_MEMPOOL,
                         .block = -1,
                         .mempool = pool,
                         .buffer_id = slot->buffer_id};
    pool->used_bytes += n;
    if (pool->used_bytes > pool->used_high) {
        pool->used_high = pool->used_bytes;
    }

    mc__ptr_index_add(pool->ctx, slot);
    return slot->ptr;
}

mc_status_t mc_mem_pool_current(mc_ctx_t *ctx, mc_mem_pool_t **out_pool) {
    MC_CTX_REQUIRED(ctx);
    if (out_pool == nullptr) {
        return MC_EINVAL;
    }

    *out_pool = nullptr;

    if (ctx->mempool_current != nullptr) {
        *out_pool = ctx->mempool_current;
        return MC_OK;
    }

    return mc_device_mem_pool(ctx, out_pool);
}

mc_status_t mc_mem_pool_set_current(mc_ctx_t *ctx, mc_mem_pool_t *pool) {
    MC_CTX_GUARD(ctx);
    /* With no context, the pool's own, as libcuda's (memory/mem_states, no_ctx). */
    if (ctx == nullptr && pool != nullptr) {
        ctx = pool->ctx;
    }

    if (ctx == nullptr || pool == nullptr || pool->ctx != ctx || pool->imported ||
        pool->destroyed) {
        return MC_EINVAL;
    }

    ctx->mempool_current = pool == ctx->mempool ? nullptr : pool;
    return MC_OK;
}

static bool is_device(const mc_mem_location_t *where, int *out_count) {
    return where->type == MC_MEM_LOCATION_TYPE_DEVICE && mc__gpu_count(out_count) == MC_OK &&
           where->id >= 0 && where->id < *out_count;
}

mc_status_t mc_mem_pool_get_access(const mc_mem_pool_t *pool, const mc_mem_location_t *location,
                                   uint32_t *out_flags) {
    MC_PROCESS_GUARD();
    int n = 0;

    if (pool == nullptr || location == nullptr || out_flags == nullptr) {
        return MC_EINVAL;
    }

    if (location->type == MC_MEM_LOCATION_TYPE_HOST) {
        *out_flags = MC_POINTER_ACCESS_NONE;
        return MC_OK;
    }

    if (!is_device(location, &n)) {
        return MC_EINVAL;
    }

    *out_flags = location->id == pool->ctx->device_index || pool->peer[location->id] != nullptr
                     ? MC_POINTER_ACCESS_READWRITE
                     : MC_POINTER_ACCESS_NONE;
    return MC_OK;
}

/* A descriptor's refusal, if any: each is checked before any applies. */
static mc_status_t access_check(const mc_mem_pool_t *pool, const mc_mem_access_desc_t *d) {
    int n = 0;

    if (d->location.type == MC_MEM_LOCATION_TYPE_HOST) {
        return MC_EUNSUPPORTED;
    }

    if (d->location.type != MC_MEM_LOCATION_TYPE_DEVICE) {
        return MC_EINVAL;
    }

    if (!is_device(&d->location, &n)) {
        return MC_EDEVICE;
    }

    if (d->flags == MC_POINTER_ACCESS_READ) {
        return MC_EUNSUPPORTED;
    }

    if (d->flags == MC_POINTER_ACCESS_NONE) {
        return d->location.id == pool->ctx->device_index ? MC_EDEVICE : MC_OK;
    }

    return d->flags == MC_POINTER_ACCESS_READWRITE ? MC_OK : MC_EINVAL;
}

/* Unmap chunks [0, end) for the GPU `uuid` names. */
static void unmap_chunks_for(mc_mem_pool_t *pool, uint32_t end, const NvU8 *uuid) {
    for (uint32_t c = 0; c < end; c++) {
        if (pool->h_chunk[c] != 0) {
            unmap_chunk_for(pool, c, uuid);
        }
    }
}

/* Take `peer`'s access away: its mappings of the pool's chunks, then the link. */
static void revoke(mc_mem_pool_t *pool, int peer) {
    unmap_chunks_for(pool, pool->chunks, pool->peer[peer]->inst_uuid);
    mc__gpu_peer_unlink(pool->ctx->gpu, pool->peer[peer]);
    pool->peer[peer] = nullptr;
}

/* Give device `peer` READWRITE: the link, then each chunk mapped for it. */
static mc_status_t grant(mc_mem_pool_t *pool, int peer) {
    const mc_gpu_t *gpu;
    mc_status_t st = mc__gpu_peer_link(pool->ctx->gpu, peer, &gpu);

    if (st != MC_OK) {
        return st;
    }

    for (uint32_t c = 0; c < pool->chunks; c++) {
        if (pool->h_chunk[c] != 0 && map_chunk_for(pool, c, gpu->inst_uuid) != NV_OK) {
            unmap_chunks_for(pool, c, gpu->inst_uuid);
            mc__gpu_peer_unlink(pool->ctx->gpu, gpu);
            return MC_EIOCTL;
        }
    }

    pool->peer[peer] = gpu;
    return MC_OK;
}

mc_status_t mc_mem_pool_set_access(mc_mem_pool_t *pool, const mc_mem_access_desc_t *descs,
                                   size_t count) {
    MC_PROCESS_GUARD();
    if (pool == nullptr || (descs == nullptr && count != 0)) {
        return MC_EINVAL;
    }

    for (size_t i = 0; i < count; i++) {
        mc_status_t st = access_check(pool, &descs[i]);

        if (st != MC_OK) {
            return st;
        }
    }

    for (size_t i = 0; i < count; i++) {
        int id = descs[i].location.id;
        mc_status_t st = MC_OK;

        if (id == pool->ctx->device_index) {
            continue;
        }

        if (descs[i].flags == MC_POINTER_ACCESS_NONE && pool->peer[id] != nullptr) {
            revoke(pool, id);
        } else if (descs[i].flags == MC_POINTER_ACCESS_READWRITE && pool->peer[id] == nullptr) {
            st = grant(pool, id);
        }

        if (st != MC_OK) {
            return st;
        }
    }

    return MC_OK;
}

/* Give back a piece's units and bytes. */
void mc__mempool_unuse(mc_mem_pool_t *pool, const mc_alloc_t *slot, uint32_t *out_unit,
                       uint32_t *out_count) {
    *out_unit = (uint32_t)((slot->gpu_va - pool->base) / MC_POOL_UNIT_BYTES);
    *out_count = (uint32_t)(slot->size / MC_POOL_UNIT_BYTES);
    mc__bits_clear_run(pool->used, *out_unit, *out_count);
    pool->used_bytes -= slot->requested;
}

static bool chunk_free(const mc_mem_pool_t *pool, uint32_t c) {
    uint32_t lo = c * MC_POOL_CHUNK_UNITS;
    uint32_t hi = lo + MC_POOL_CHUNK_UNITS;

    for (uint32_t w = 0; w < MC_POOL_CHUNK_WORDS; w++) {
        if (pool->used[(size_t)c * MC_POOL_CHUNK_WORDS + w] != 0) {
            return false;
        }
    }

    for (size_t i = 0; i < pool->n_pending; i++) {
        if (pool->pending[i].unit < hi && pool->pending[i].unit + pool->pending[i].count > lo) {
            return false;
        }
    }

    return true;
}

/* An imported chunk is the importer's object under its client, as libcuda
 * frees it; a pool's own is under the device. */
void mc__mempool_free_chunk(mc_mem_pool_t *pool, uint32_t c) {
    mc_ctx_t *ctx = pool->ctx;

    mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, pool->imported ? ctx->h_client : ctx->h_device,
                       pool->h_chunk[c], "pool_chunk");
    pool->h_chunk[c] = 0;
}

/* Release free chunks from the end while the pool keeps at least `keep` bytes,
 * as libcuda's trim does: a trim to 1 MiB keeps one 32 MiB chunk
 * (cards/memory/cuMemAllocAsync.md; probes/memory/mem_pool_reuse). */
void mc__mempool_release_to(mc_mem_pool_t *pool, NvU64 keep) {
    while (pool->chunks > 0 && chunk_free(pool, pool->chunks - 1)) {
        uint32_t c = pool->chunks - 1;

        if (pool->h_chunk[c] != 0) {
            if (reserved_of(pool) - MC_POOL_CHUNK_BYTES < keep) {
                break;
            }

            unmap_chunk_all(pool, c);
            mc__mempool_free_chunk(pool, c);
        }

        pool->chunks--;
    }
}

static void unlink_mempool(mc_mem_pool_t *pool) {
    mc_ctx_t *ctx = pool->ctx;

    for (mc_mem_pool_t **link = &ctx->mempools; *link != nullptr; link = &(*link)->next) {
        if (*link == pool) {
            *link = pool->next;
            return;
        }
    }
}

/* Free the pool: its UVM range first, then its chunks when `teardown` (the
 * context's fini).  Without teardown the pool holds no chunk: a destroyed pool
 * goes only once it has given them all back.  Then its address range and the
 * pool itself. */
void mc__mempool_finish(mc_mem_pool_t *pool, bool teardown) {
    mc_ctx_t *ctx = pool->ctx;

    mc__uvm_free_range(ctx->uvm_fd, pool->base, "pool");
    for (int g = 0; g < MC_MAX_DEVICES; g++) {
        if (pool->peer[g] != nullptr) {
            mc__gpu_peer_unlink(ctx->gpu, pool->peer[g]);
            pool->peer[g] = nullptr;
        }
    }

    for (uint32_t c = 0; teardown && c < pool->chunks; c++) {
        if (pool->h_chunk[c] != 0) {
            mc__mempool_free_chunk(pool, c);
        }
    }

    release_range(ctx, pool);
    if (pool->export_fd >= 0) {
        close(pool->export_fd);
    }

    if (pool == ctx->mempool) {
        ctx->mempool = nullptr;
    } else {
        unlink_mempool(pool);
    }

    free(pool->h_chunk);
    free(pool->chunk_id);
    free(pool->spans);
    free(pool->used);
    free(pool->pending);
    free(pool->later); /* their allocations went with the context's */
    free(pool);
}

/* A destroyed pool goes once it holds no chunk. */
void mc__mempool_settle(mc_mem_pool_t *pool, NvU64 keep) {
    mc__mempool_release_to(pool, keep);
    if (pool->destroyed && pool->chunks == 0) {
        mc__mempool_finish(pool, false);
    }
}

void mc__mempool_free_now(mc_ctx_t *ctx, mc_alloc_t *slot) {
    mc_mem_pool_t *pool = slot->mempool;
    uint32_t unit;
    uint32_t count;

    (void)ctx;
    mc__mempool_unuse(pool, slot, &unit, &count);
    if (pool == pool->ctx->mempool) {
        mc__mempool_release_to(pool, pool->threshold);
    } else {
        mc__mempool_settle(pool, pool->destroyed ? 0 : pool->threshold);
    }
}

mc_status_t mc_mem_pool_trim_to(mc_mem_pool_t *pool, size_t keep) {
    MC_PROCESS_GUARD();
    if (pool == nullptr) {
        return MC_EINVAL;
    }

    mc__mempool_release_to(pool, keep);
    return MC_OK;
}

uint64_t mc__mempool_block_id(const mc_alloc_t *slot, uint64_t off) {
    const mc_mem_pool_t *pool = slot->mempool;

    return pool != nullptr ? pool->chunk_id[(slot->gpu_va + off - pool->base) / MC_POOL_CHUNK_BYTES]
                           : 0;
}

mc_mem_handle_type_t mc__mempool_handle_types(const mc_mem_pool_t *pool) {
    return pool != nullptr && pool->shareable ? MC_MEM_HANDLE_POSIX_FD : MC_MEM_HANDLE_NONE;
}

mc_status_t mc_mem_pool_get_attribute(mc_mem_pool_t *pool, mc_mem_pool_attr_t attr, void *value) {
    MC_PROCESS_GUARD();
    int i;
    uint64_t v;

    if (pool == nullptr || value == nullptr) {
        return MC_EINVAL;
    }

    switch (attr) {
    case MC_MEM_POOL_ATTR_REUSE_FOLLOW_EVENT_DEPENDENCIES:
        i = pool->reuse_events;
        break;
    case MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC:
        i = pool->reuse_opportunistic;
        break;
    case MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES:
        i = pool->reuse_internal;
        break;
    case MC_MEM_POOL_ATTR_RELEASE_THRESHOLD:
        v = pool->threshold;
        memcpy(value, &v, sizeof(v));
        return MC_OK;
    case MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT:
        v = reserved_of(pool);
        memcpy(value, &v, sizeof(v));
        return MC_OK;
    case MC_MEM_POOL_ATTR_RESERVED_MEM_HIGH:
        v = pool->reserved_high;
        memcpy(value, &v, sizeof(v));
        return MC_OK;
    case MC_MEM_POOL_ATTR_USED_MEM_CURRENT:
        v = pool->used_bytes;
        memcpy(value, &v, sizeof(v));
        return MC_OK;
    case MC_MEM_POOL_ATTR_USED_MEM_HIGH:
        v = pool->used_high;
        memcpy(value, &v, sizeof(v));
        return MC_OK;
    case MC_MEM_POOL_ATTR_ALLOCATION_TYPE:
        i = 1; /* CU_MEM_ALLOCATION_TYPE_PINNED: libmc makes pinned pools only */
        break;
    case MC_MEM_POOL_ATTR_EXPORT_HANDLE_TYPES:
        i = pool->shareable ? 1 : 0; /* CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR, or NONE */
        break;
    case MC_MEM_POOL_ATTR_LOCATION_ID:
        i = pool->ctx->ordinal;
        break;
    case MC_MEM_POOL_ATTR_LOCATION_TYPE:
        i = 1; /* CU_MEM_LOCATION_TYPE_DEVICE */
        break;
    case MC_MEM_POOL_ATTR_MAX_POOL_SIZE:
        /* An imported pool's range is its exporter's chunks: libcuda reports that size. */
        v = pool->imported ? pool->size : pool->max_size;
        memcpy(value, &v, sizeof(v));
        return MC_OK;
    case MC_MEM_POOL_ATTR_HW_DECOMPRESS_ENABLED:
        /* measured: A2 615.71.09; varies with the decompression usage flag at creation,
         * which mc_mem_pool_props_t does not carry, so every pool libmc makes reads 0. */
        i = 0;
        break;
    default:
        return MC_EINVAL;
    }

    memcpy(value, &i, sizeof(i));
    return MC_OK;
}

mc_status_t mc_mem_pool_set_attribute(mc_mem_pool_t *pool, mc_mem_pool_attr_t attr,
                                      const void *value) {
    MC_PROCESS_GUARD();
    int i;
    uint64_t v;

    if (pool == nullptr || value == nullptr) {
        return MC_EINVAL;
    }

    memcpy(&i, value, sizeof(i));
    switch (attr) {
    case MC_MEM_POOL_ATTR_REUSE_FOLLOW_EVENT_DEPENDENCIES:
        pool->reuse_events = i != 0;
        return MC_OK;
    case MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC:
        pool->reuse_opportunistic = i != 0;
        return MC_OK;
    case MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES:
        pool->reuse_internal = i != 0;
        return MC_OK;
    default:
        break;
    }

    memcpy(&v, value, sizeof(v));
    switch (attr) {
    case MC_MEM_POOL_ATTR_RELEASE_THRESHOLD:
        pool->threshold = v;
        return MC_OK;
    case MC_MEM_POOL_ATTR_RESERVED_MEM_HIGH:
        /* Only a reset, to what the pool holds now. */
        if (v != 0) {
            return MC_EINVAL;
        }

        pool->reserved_high = reserved_of(pool);
        return MC_OK;
    case MC_MEM_POOL_ATTR_USED_MEM_HIGH:
        if (v != 0) {
            return MC_EINVAL;
        }

        pool->used_high = pool->used_bytes;
        return MC_OK;
    default:
        return MC_EINVAL;
    }
}

void mc__mempool_fini(mc_ctx_t *ctx) {
    while (ctx->mempools != nullptr) {
        mc__mempool_finish(ctx->mempools, true);
    }

    if (ctx->mempool != nullptr) {
        mc__mempool_finish(ctx->mempool, true);
    }

    ctx->mempool_current = nullptr;
}
