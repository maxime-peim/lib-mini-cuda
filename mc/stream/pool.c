/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/pool.c — which stream may reuse what, and when, for stream-ordered
 * memory: mc_malloc_async, mc_malloc_from_pool_async and mc_free_async, the
 * pending-free and free-later rules they follow, the synchronize and stream-exit
 * hooks that retire a stream's frees, and mc_mem_pool_destroy, whose first step
 * retires the frees that have run.  The pool's chunks, bitmap, reservations and
 * teardown are memory/pool/mempool.c's; the state is mempool_state.h's.
 *
 * The rules.  A piece freed with mc_free_async is not yet free to every stream:
 * it is `pending`, tagged with the freeing stream and the submission its channel
 * had reached, and each stream may reuse it only as the reuse policies allow
 * (usable).  A synchronize of the freeing stream retires its pending pieces.
 * `later` holds the frees of non-pool pointers (cuMemAlloc's) that
 * mc_free_async was given: they are freed at the first synchronize after their
 * channel reaches the payload they were given.  A pool that cannot grow reuses
 * other streams' pending pieces under an internal dependency (place_owed).
 *
 * Measured on an A2 with driver 615.71.09 (libcuda-research
 * reverse/parity/cards/memory/cuMemAllocAsync.md and cuMemFreeAsync.md, and the
 * probes in reverse/parity/probes/memory/mem_pool_track):
 *   - memory freed on a stream is reused at once by that stream, by another once
 *     it has waited on an event recorded after the free, and with opportunistic
 *     reuse by any once the free has run; libcuda makes an internal dependency
 *     only when the pool cannot grow (mem_pool_track);
 *   - a destroy releases the free chunks and the range; with allocations live it
 *     makes no call, and the pool goes at the synchronize that releases its last
 *     chunk.
 *
 * libmc's own choices, not measured: the reuse policies' defaults are libcuda's,
 * but the code that decides a free has run is libmc's (the channel's semaphore).
 */

#include "stream/pool.h"

#include "base/bits.h"
#include "base/log.h"
#include "base/table.h"
#include "channel/submit.h"
#include "memory/alloc.h"
#include "memory/pool/mempool.h"
#include "memory/pool/mempool_state.h"
#include "memory/ptr_index.h"
#include "stream/mempool_marks.h"
#include "stream/stream.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Whether a free queued at `payload` on `ch` has run.  A broken channel runs
 * nothing more, so its frees count as run: the GPU will not touch that memory
 * again. */
static bool free_ran(const mc_channel_t *ch, uint32_t payload) {
    return ch == nullptr || mc__channel_retired(ch, payload) ||
           mc__channel_fault_status(ch) != MC_OK;
}

/* Whether stream `s` may reuse the memory of `e` now. */
static bool usable(const mc_mem_pool_t *pool, const mc_pool_pending_t *e, const mc_stream_t *s) {
    if (e->stream == s) {
        return true;
    }

    /* A destroyed stream's free that has run: libcuda's worker has released
     * it by then (libcuda-research memory/mem_free_destroy, pool-running/). */
    if ((e->stream == nullptr || pool->reuse_opportunistic) && free_ran(e->ch, e->payload)) {
        return true;
    }

    for (size_t i = 0; pool->reuse_events && i < sizeof(s->waited) / sizeof(s->waited[0]); i++) {
        if (s->waited[i].ch == e->ch && (int32_t)(s->waited[i].payload - e->payload) >= 0) {
            return true;
        }
    }

    return false;
}

/* A pool that cannot grow: the first fit over every unit not in use, the
 * pending frees of other streams included, `s`'s next work waiting for each
 * of those frees.  libcuda makes this internal dependency only then
 * (probes/memory/mem_pool_track, internal/). */
static int64_t place_owed(mc_mem_pool_t *pool, uint32_t count, mc_stream_t *s) {
    int64_t at = mc__bits_find_run(pool->used, mc__mempool_units(pool), count);
    uint32_t end = (uint32_t)at + count;

    for (size_t i = 0; at >= 0 && i < pool->n_pending; i++) {
        const mc_pool_pending_t *e = &pool->pending[i];

        if (e->unit < end && e->unit + e->count > (uint32_t)at && !usable(pool, e, s) &&
            !mc__stream_owe(s, e->ch, e->payload)) {
            return -1;
        }
    }

    return at;
}

/* Where `count` units go for stream `s`: first fit over what `s` may use,
 * else the free run at the end, grown by the chunks it lacks, else other
 * streams' pending frees under an internal dependency.  -1 if the pool
 * cannot hold them. */
static int64_t place(mc_mem_pool_t *pool, uint32_t count, mc_stream_t *s) {
    uint32_t units = mc__mempool_units(pool);
    size_t words = (size_t)pool->chunks * MC_POOL_CHUNK_WORDS;
    uint32_t tail = 0;
    uint64_t *blocked = nullptr;
    int64_t at = -1;

    if (units > 0) {
        blocked = malloc(words * sizeof(*blocked));
        if (blocked == nullptr) {
            return -1;
        }

        /* The stream's own frees first, as libcuda takes them before a lower
         * block another stream freed (probes/memory/mem_pool_track, a/4). */
        memset(blocked, 0xff, words * sizeof(*blocked));
        for (size_t i = 0; i < pool->n_pending; i++) {
            if (pool->pending[i].stream == s) {
                mc__bits_clear_run(blocked, pool->pending[i].unit, pool->pending[i].count);
            }
        }

        at = mc__bits_find_run(blocked, units, count);
        if (at >= 0) {
            free(blocked);
            return at;
        }

        memcpy(blocked, pool->used, words * sizeof(*blocked));
        for (size_t i = 0; i < pool->n_pending; i++) {
            if (!usable(pool, &pool->pending[i], s)) {
                mc__bits_set_run(blocked, pool->pending[i].unit, pool->pending[i].count);
            }
        }

        at = mc__bits_find_run(blocked, units, count);
        while (at < 0 && tail < units &&
               !(blocked[(units - 1 - tail) / 64] >> ((units - 1 - tail) % 64) & 1)) {
            tail++;
        }

        free(blocked);
    }

    if (at >= 0) {
        return at;
    }

    if (!mc__mempool_grow(pool, (count - tail + MC_POOL_CHUNK_UNITS - 1) / MC_POOL_CHUNK_UNITS)) {
        return pool->reuse_internal ? place_owed(pool, count, s) : -1;
    }

    return units - tail;
}

mc_status_t mc_malloc_from_pool_async(mc_mem_pool_t *pool, size_t n, mc_stream_t *stream,
                                      void **out_ptr) {
    MC_PROCESS_GUARD();
    mc_ctx_t *ctx;
    mc_stream_t *s;
    mc_alloc_t *slot;
    uint32_t count;
    int64_t at;

    if (out_ptr == nullptr) {
        return MC_EINVAL;
    }

    *out_ptr = nullptr;

    if (pool == nullptr || pool->imported || pool->destroyed) {
        return MC_EINVAL;
    }

    /* More than the pool can ever hold, as libcuda's 64 GiB on a 16 GB board
     * (memory/mem_claims_pointer, cuMemAllocAsync/oom/64GiB). */
    if (n > pool->size) {
        return MC_EALLOC;
    }

    ctx = pool->ctx;
    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINVAL;
    }

    if (n == 0) {
        return MC_OK;
    }

    if (!mc__mempool_mark_stream(ctx, s)) {
        return MC_EALLOC;
    }

    count = (uint32_t)((n + MC_POOL_UNIT_BYTES - 1) / MC_POOL_UNIT_BYTES);
    slot = mc__alloc_table_insert(ctx);
    if (slot == nullptr) {
        return MC_EALLOC;
    }

    at = place(pool, count, s);
    if (at < 0) {
        MC_ERROR_LOG("mc_malloc_from_pool_async(%zu): the pool cannot hold it", n);
        return MC_EALLOC;
    }

    *out_ptr = mc__mempool_record(pool, slot, (uint32_t)at, count, n);
    return MC_OK;
}

mc_status_t mc_malloc_async(mc_ctx_t *ctx, size_t n, mc_stream_t *stream, void **out_ptr) {
    MC_CTX_GUARD(ctx);
    ctx = mc__stream_ctx(ctx, stream);
    mc_mem_pool_t *pool = nullptr;
    mc_status_t rc;

    /* libcuda refuses an allocation from a host function, measured for cuMemAllocAsync on
     * another stream (libcuda-research stream/host_func_call, memalloc_async). */
    if (mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    if (out_ptr == nullptr) {
        return MC_EINVAL;
    }

    *out_ptr = nullptr;

    rc = mc_mem_pool_current(ctx, &pool);
    if (rc != MC_OK) {
        return rc;
    }

    return mc_malloc_from_pool_async(pool, n, stream, out_ptr);
}

/* libcuda's free of a pointer imported with a size of 0 fails, and so does
 * that of any later import of the same pointer: its size-0 record stays and
 * is the one found (mem_pool_import_size). */
static bool zero_import_at(mc_ctx_t *ctx, const void *p) {
    for (int i = 0; i < ctx->alloc_len; i++) {
        const mc_alloc_t *a = &ctx->allocs[i];

        if (a->ptr == p && a->kind == MC_ALLOC_MEMPOOL && a->mempool->imported &&
            a->requested == 0) {
            return true;
        }
    }

    return false;
}

/* A pointer that is not a pool piece (cuMemAlloc's, say) given to
 * mc_free_async on `s`: kept in the device pool's `later` list, with the
 * channel and payload it waits for, and released as mc_free releases it at a
 * synchronize of `s`, as libcuda does: another stream's synchronize, or the
 * context's, leaves it (libcuda-research memory/mem_free_destroy, alive/).
 * MC_EALLOC when the device pool cannot be made or its list cannot grow. */
static mc_status_t free_later(mc_ctx_t *ctx, void *p, const mc_stream_t *s, mc_point_t at) {
    mc_mem_pool_t *pool = nullptr;

    if (mc_device_mem_pool(ctx, &pool) != MC_OK) {
        return MC_EALLOC;
    }

    for (size_t i = 0; i < pool->n_later; i++) {
        if (pool->later[i].p == p) {
            return MC_EINVAL;
        }
    }

    if (pool->n_later == (size_t)pool->cap_later) {
        mc_pool_later_t *grown =
            mc__table_grow(pool->later, &pool->cap_later, sizeof(*pool->later), 4);
        if (grown == nullptr) {
            return MC_EALLOC;
        }

        pool->later = grown;
    }

    pool->later[pool->n_later++] = (mc_pool_later_t){p, s, at.ch, at.payload};
    return MC_OK;
}

mc_status_t mc_free_async(mc_ctx_t *ctx, void *p, mc_stream_t *stream) {
    MC_CTX_GUARD(ctx);
    ctx = mc__stream_ctx(ctx, stream);
    mc_mem_pool_t *pool;
    mc_point_t at;
    mc_status_t rc;
    mc_alloc_t *slot;
    mc_stream_t *s;
    uint32_t unit;
    uint32_t count;

    if (ctx == nullptr) {
        return MC_ECONTEXT;
    }

    if (p == nullptr) {
        return MC_EINVAL;
    }

    slot = mc__alloc_table_lookup(ctx, p);
    s = mc__stream_resolve(ctx, stream);
    if (slot == nullptr || s == nullptr) {
        return MC_EINVAL;
    }

    rc = mc__stream_point(s, &at);
    if (rc != MC_OK) {
        return rc;
    }

    if (slot->kind != MC_ALLOC_MEMPOOL) {
        return free_later(ctx, p, s, at);
    }

    pool = slot->mempool;
    if (pool->imported && zero_import_at(ctx, p)) {
        return MC_EINVAL;
    }

    if (!mc__mempool_mark_stream(ctx, s)) {
        return MC_EALLOC;
    }

    mc__mempool_unuse(pool, slot, &unit, &count);
    if (!mc__mempool_add_pending(pool, (mc_pool_pending_t){unit, count, s, at.ch, at.payload})) {
        /* No room to remember the free: keep the units until the stream has
         * run, rather than hand them out under its work. */
        mc__bits_set_run(pool->used, unit, count);
        pool->used_bytes += slot->requested;
        return MC_EALLOC;
    }

    mc__ptr_index_remove(slot->ptr);
    memset(slot, 0, sizeof(*slot));
    mc__mempool_mark_free(ctx, s);
    return MC_OK;
}

/* Frees whose stream has run them are free to every stream. */
static void forget_retired(mc_mem_pool_t *pool) {
    for (size_t i = pool->n_pending; i-- > 0;) {
        if (free_ran(pool->pending[i].ch, pool->pending[i].payload)) {
            mc__mempool_drop_pending(pool, i);
        }
    }
}

/* Forget `pool`'s size-0 imports as it goes: their free fails, as libcuda's
 * (memory/mem_pool_import_size, near/size/0), so they would keep a dangling
 * pool; a free of one after the destroy is MC_EINVAL all the same.  What
 * libcuda's destroy does with one held is not measured. */
static void drop_empty_imports(mc_mem_pool_t *pool) {
    mc_ctx_t *ctx = pool->ctx;

    for (int i = 0; i < ctx->alloc_len; i++) {
        mc_alloc_t *slot = &ctx->allocs[i];

        if (slot->ptr != nullptr && slot->kind == MC_ALLOC_MEMPOOL && slot->mempool == pool) {
            mc__ptr_index_remove(slot->ptr);
            memset(slot, 0, sizeof(*slot));
        }
    }
}

mc_status_t mc_mem_pool_destroy(mc_mem_pool_t *pool) {
    MC_PROCESS_GUARD();
    mc_ctx_t *ctx;

    if (pool == nullptr || pool->destroyed || pool == pool->ctx->mempool) {
        return MC_EINVAL;
    }

    /* An imported pool whose pointer is still held, as libcuda refuses it
     * (memory/mem_claims_pool, cuMemPoolDestroy/imported/child; mem_pool's,
     * every pointer freed, succeeds). */
    if (pool->imported && pool->used_bytes != 0) {
        return MC_EINVAL;
    }

    ctx = pool->ctx;
    if (ctx->mempool_current == pool) {
        ctx->mempool_current = nullptr;
    }

    pool->destroyed = true;
    if (pool->imported) {
        drop_empty_imports(pool);
    }

    forget_retired(pool);
    mc__mempool_settle(pool, 0);
    return MC_OK;
}

/* The frees `s` made have run: it was just synchronized.  libcuda counts a
 * free as run, for releasing its chunk, only then (mem_pool_track's retire
 * cases): not at another stream's synchronize, nor at a trim, however idle
 * the GPU.  A destroyed stream's frees (a null stream) count once they have
 * run: libcuda releases those itself, on another thread
 * (libcuda-research memory/mem_free_destroy, pool-running/). */
static void forget_synchronized(mc_mem_pool_t *pool, const mc_stream_t *s) {
    for (size_t i = pool->n_pending; i-- > 0;) {
        const mc_pool_pending_t *e = &pool->pending[i];

        if (e->stream == s || (e->stream == nullptr && free_ran(e->ch, e->payload))) {
            mc__mempool_drop_pending(pool, i);
        }
    }
}

/* Free the non-pool pointers given to mc_free_async on `s` (all of them
 * have run: `s` was synchronized or destroyed with them run), and those of
 * destroyed streams that have run. */
static void release_later(mc_ctx_t *ctx, const mc_stream_t *s) {
    mc_mem_pool_t *pool = ctx->mempool;

    for (size_t i = pool != nullptr ? pool->n_later : 0; i-- > 0;) {
        mc_pool_later_t e = pool->later[i];
        mc_alloc_t *slot;

        if (!free_ran(e.ch, e.payload) || (e.stream != s && e.stream != nullptr)) {
            continue;
        }

        pool->later[i] = pool->later[--pool->n_later];
        slot = mc__alloc_table_lookup(ctx, e.p);
        if (slot != nullptr) {
            mc__alloc_release(ctx, slot, true);
        }
    }
}

/* Every pool's frees that count as run for `s`, then each releases free
 * chunks down to its threshold. */
static void settle_for(mc_ctx_t *ctx, const mc_stream_t *s) {
    mc_mem_pool_t *pool = ctx->mempool;

    release_later(ctx, s);
    if (pool != nullptr) {
        forget_synchronized(pool, s);
        mc__mempool_release_to(pool, pool->threshold);
    }

    for (mc_mem_pool_t *p = ctx->mempools, *next; p != nullptr; p = next) {
        next = p->next;
        forget_synchronized(p, s);
        mc__mempool_settle(p, p->destroyed ? 0 : p->threshold);
    }
}

void mc__mempool_synchronized(mc_ctx_t *ctx, const mc_stream_t *s) {
    settle_for(ctx, s);
}

/* `s` is going with its work maybe still running: its frees that have not
 * run lose their stream, and count once they have run. */
static void orphan(mc_mem_pool_t *pool, const mc_stream_t *s) {
    for (size_t i = 0; pool != nullptr && i < pool->n_pending; i++) {
        mc_pool_pending_t *e = &pool->pending[i];

        if (e->stream == s && !free_ran(e->ch, e->payload)) {
            e->stream = nullptr;
        }
    }
}

/* libcuda's destroy releases the stream's frees that have run, chunks
 * included, and leaves the rest to its worker thread; it does not wait
 * (libcuda-research memory/mem_free_destroy).  A non-pool pointer whose free
 * has not run is freed at a synchronize once it has: libcuda never frees it
 * (alloc/, running/), which tests/parity/cards/memory/cuMemFreeAsync.md
 * records as an intended difference. */
void mc__mempool_stream_gone(mc_ctx_t *ctx, const mc_stream_t *s) {
    mc_mem_pool_t *pool = ctx->mempool;

    mc__mempool_marks_retire(ctx, s);
    for (size_t i = 0; pool != nullptr && i < pool->n_later; i++) {
        if (pool->later[i].stream == s && !free_ran(pool->later[i].ch, pool->later[i].payload)) {
            pool->later[i].stream = nullptr;
        }
    }

    orphan(pool, s);
    for (mc_mem_pool_t *p = ctx->mempools; p != nullptr; p = p->next) {
        orphan(p, s);
    }

    settle_for(ctx, s);
}
