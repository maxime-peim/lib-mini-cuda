/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/stream.c — streams and events.
 *
 * Streams run on the context's channel pool (channel/pool.h), as libcuda's
 * do: the default stream on each TSG's first channel, another stream on the
 * channels the pool picks at its first work of each kind, shared with other
 * streams (stream/stream.h).  Every channel's semaphore counts up by one per
 * submission (channel/submit.c), so a point on a channel's timeline is one
 * 32-bit compare and an event is a point.  Waiting on the GPU is a host
 * semaphore acquire of another channel's cell; every channel's cell is
 * UVM-mapped into the same VAS, so any can see any other's.
 */

#include "stream/stream.h"

#include "base/log.h"
#include "channel/channel.h"
#include "channel/pool.h"
#include "channel/submit.h"
#include "channel/sync.h"
#include "context/context.h"
#include "hal/methods.h"
#include "stream/hostfn.h"
#include "stream/mempool_marks.h"
#include "stream/pool.h"
#include "stream/prefetch.h"
#include "stream/props.h"
#include "stream/timing.h"

#include <mc/mc.h>

#include <stdlib.h>
#include <string.h>

/* A stream or event of another context holds that context's channels, so a
 * call that names both must not mix them. */
bool mc__stream_foreign(const mc_ctx_t *ctx, const mc_stream_t *stream) {
    return stream != nullptr && !mc__stream_special(stream) && stream->ctx != ctx;
}

static bool foreign_event(const mc_ctx_t *ctx, const mc_event_t *event) {
    return event->ctx != ctx;
}

/* A NULL context with a live event names the event's context, as libcuda's calls do without a
 * current one (libcuda-research stream/stream_states: cuEventRecord, cuEventQuery... are SUCCESS).
 */
static mc_ctx_t *event_ctx(mc_ctx_t *ctx, const mc_event_t *event) {
    return ctx != nullptr || event == nullptr ? ctx : event->ctx;
}

mc_ctx_t *mc__stream_ctx(mc_ctx_t *ctx, const mc_stream_t *stream) {
    return ctx != nullptr || stream == nullptr || mc__stream_special(stream) ? ctx : stream->ctx;
}

static mc_stream_t *thread_stream(mc_ctx_t *ctx);

mc_stream_t *mc__stream_resolve(mc_ctx_t *ctx, mc_stream_t *stream) {
    if (stream == MC_STREAM_LEGACY) {
        return ctx->default_stream;
    }

    if (stream == MC_STREAM_PER_THREAD) {
        return thread_stream(ctx);
    }

    return stream != nullptr ? stream : ctx->default_stream;
}

mc_channel_t *mc__stream_gr(mc_stream_t *s) {
    if (s->gr == nullptr) {
        s->gr = mc__pool_pick_gr(s->ctx->pool);
    }

    return s->gr;
}

mc_channel_t *mc__stream_copy(mc_stream_t *s, bool to_device) {
    mc_channel_t **ch = to_device ? &s->to_dev : &s->from_dev;
    mc_pool_t *pool = s->ctx->pool;

    if (*ch == nullptr) {
        *ch = mc__pool_pick_copy(pool, mc__pool_copy_tsg(pool, to_device));
    }

    return *ch;
}

mc_channel_t *mc__stream_compute(mc_stream_t *s) {
    return mc_feature_supported(s->ctx, MC_FEAT_KERNEL_LAUNCH) ? mc__stream_gr(s) : nullptr;
}

static bool passed(mc_point_t p) {
    return p.ch == nullptr || mc__channel_retired(p.ch, p.payload);
}

/* libcuda's blocking order (libcuda-research cards/stream/cuStreamCreate.md, "Blocking and
 * non-blocking"): the NULL stream, legacy included, and every blocking stream and per-thread
 * stream of the context are ordered with each other both ways, and a blocking or per-thread
 * stream with the NULL stream only.  Non-blocking streams are ordered with neither. */
static bool in_block_order(const mc_stream_t *s) {
    return s->per_thread || (s->flags & MC_STREAM_NON_BLOCKING) == 0;
}

/* Whether `s`'s next submission on `ch` must wait for `t`'s pending work: `s` and `t` in the
 * order, one of them the NULL stream, and `t`'s last point not yet passed (then it is elided,
 * as libcuda's is). */
static bool orders_after(const mc_stream_t *s, const mc_stream_t *t, const mc_channel_t *ch) {
    bool with_null = s == s->ctx->default_stream || t == t->ctx->default_stream;

    return s != t && with_null && in_block_order(s) && in_block_order(t) && t->last.ch != ch &&
           !passed(t->last);
}

/* The streams `s` may follow, one at a time: every stream of the context for the NULL stream,
 * the NULL stream for any other (null after the last).  Null `t` starts the walk. */
static mc_stream_t *next_peer(mc_stream_t *s, mc_stream_t *t) {
    if (s == s->ctx->default_stream) {
        return t == nullptr ? s->ctx->streams : t->next;
    }

    return t == nullptr ? s->ctx->default_stream : nullptr;
}

/* Puts each pending peer's work in `s`'s owed waits, which the submission about to be made
 * acquires.  A full owed table is first submitted as a join (mc__stream_point), so the waits it
 * held are ordered before the rest; then the stream's later work follows them all.  False when
 * that join's channel faulted. */
static bool owe_peers(mc_stream_t *s, mc_channel_t *ch) {
    for (mc_stream_t *t = next_peer(s, nullptr); t != nullptr; t = next_peer(s, t)) {
        mc_point_t ignored;

        if (!orders_after(s, t, ch) || mc__stream_owe(s, t->last.ch, t->last.payload)) {
            continue;
        }

        if (mc__stream_point(s, &ignored) != MC_OK) {
            return false;
        }

        MC_CHECK(mc__stream_owe(s, t->last.ch, t->last.payload), "owed waits full after a join");
    }

    return true;
}

/* A submission on `ch` for `s`.  `order` is false for a join, which must not owe the peers again.
 */
static uint32_t *begin_ordered(mc_stream_t *s, mc_channel_t *ch, uint32_t bytes,
                               uint32_t *out_payload, bool order) {
    if (order && !owe_peers(s, ch)) {
        return nullptr;
    }

    mc_point_t last = s->last;
    uint32_t *pb = mc__channel_begin_bytes(ch, bytes, out_payload);

    if (pb == nullptr) {
        return nullptr;
    }

    if (last.ch != ch && !passed(last)) {
        pb = mc__write_sem_acquire(pb, ch->subchannel, last.ch->sema_gpu_va, last.payload);
        mc__channel_depend(ch, *out_payload, last.ch, last.payload);
    }

    for (uint32_t i = 0; i < s->n_owed; i++) {
        mc_point_t o = s->owed[i];

        if (o.ch != ch && !passed(o)) {
            pb = mc__write_sem_acquire(pb, ch->subchannel, o.ch->sema_gpu_va, o.payload);
            mc__channel_depend(ch, *out_payload, o.ch, o.payload);
        }
    }

    s->n_owed = 0;
    if (s->hf_unacquired) {
        pb = mc__write_sem_acquire(pb, ch->subchannel, (NvU64)(uintptr_t)mc__hostfn_cell(s->ctx),
                                   s->hf_payload);
        s->hf_unacquired = false;
    }

    pb = mc__mempool_write_marks(s, ch, pb);
    mc__pool_used(s->ctx->pool, ch);
    s->last = (mc_point_t){ch, *out_payload};
    return pb;
}

uint32_t *mc__stream_begin_bytes(mc_stream_t *s, mc_channel_t *ch, uint32_t bytes,
                                 uint32_t *out_payload) {
    return begin_ordered(s, ch, bytes, out_payload, true);
}

uint32_t *mc__stream_begin(mc_stream_t *s, mc_channel_t *ch, uint32_t *out_payload) {
    return mc__stream_begin_bytes(s, ch, MC_PB_SUBMIT_BYTES, out_payload);
}

bool mc__stream_owe(mc_stream_t *s, const mc_channel_t *ch, uint32_t payload) {
    if (ch == nullptr) {
        return true; /* work the CPU did: nothing to wait for */
    }

    for (uint32_t i = 0; i < s->n_owed; i++) {
        if (s->owed[i].ch == ch) {
            if ((int32_t)(payload - s->owed[i].payload) > 0) {
                s->owed[i].payload = payload;
            }

            return true;
        }
    }

    if (s->n_owed == MC_STREAM_OWED) {
        return false;
    }

    s->owed[s->n_owed++] = (mc_point_t){ch, payload};
    return true;
}

mc_status_t mc__stream_release(mc_stream_t *s, mc_point_t *out) {
    mc_channel_t *ch = s->last.ch != nullptr ? (mc_channel_t *)s->last.ch : mc__stream_gr(s);
    uint32_t payload;
    uint32_t *pb;

    if (ch == nullptr) {
        return MC_EINTERNAL;
    }

    /* An ordinary submission: it owes the peers' work as any other does. */
    pb = mc__stream_begin(s, ch, &payload);
    if (pb == nullptr) {
        return mc__channel_fault_status(ch);
    }

    pb = mc__write_sem_release(pb, ch->subchannel, ch->sema_gpu_va, payload);
    *out = (mc_point_t){ch, payload};
    return mc__channel_publish(ch, pb, s->ctx->vf_doorbell);
}

/* Submit the waits the stream holds: their acquires, then a release. */
static mc_status_t flush_owed(mc_stream_t *s) {
    mc_channel_t *ch = s->last.ch != nullptr ? (mc_channel_t *)s->last.ch : mc__stream_gr(s);
    uint32_t payload;
    uint32_t *pb = begin_ordered(s, ch, MC_PB_SUBMIT_BYTES, &payload, false);

    if (pb == nullptr) {
        return mc__channel_fault_status(ch);
    }

    pb = mc__write_sem_release(pb, ch->subchannel, ch->sema_gpu_va, payload);
    return mc__channel_publish(ch, pb, s->ctx->vf_doorbell);
}

mc_status_t mc__stream_point(mc_stream_t *s, mc_point_t *out) {
    mc_status_t rc = MC_OK;
    bool holds = s->hf_unacquired;

    for (uint32_t i = 0; i < s->n_owed; i++) {
        holds = holds || !passed(s->owed[i]);
    }

    if (holds) {
        rc = flush_owed(s);
    }

    if (!holds) {
        s->n_owed = 0;
    }

    *out = s->last;
    return rc;
}

mc_status_t mc__stream_fault_status(const mc_stream_t *s) {
    mc_status_t rc = s->last.ch != nullptr ? mc__channel_fault_status(s->last.ch) : MC_OK;

    for (uint32_t i = 0; rc == MC_OK && i < s->n_owed; i++) {
        if (!passed(s->owed[i])) {
            rc = mc__channel_fault_status(s->owed[i].ch);
        }
    }

    return rc;
}

static void keep_first_error(mc_status_t *first, mc_status_t rc) {
    if (*first == MC_OK) {
        *first = rc;
    }
}

/* Wait for a point; a null channel has passed. */
static mc_status_t wait_point(mc_point_t p) {
    return p.ch == nullptr ? MC_OK : mc__channel_wait(p.ch, p.payload);
}

/* The stream's host functions, then its prefetches.  A prefetch may acquire the same
 * count, so when the count's wait is refused the prefetches are not waited for. */
static mc_status_t wait_hostfn_prefetch(mc_stream_t *s) {
    mc_status_t rc = mc__hostfn_wait(s->ctx, s->hf_payload);

    if (rc == MC_OK) {
        /* A prefetch waits for the stream's earlier work, so it completes last. */
        mc__prefetch_wait(s);
    }

    return rc;
}

/* Wait for everything queued on the stream: its latest submission (the
 * stream is in order, so everything before it), the waits it holds, and its
 * prefetches, even when one is broken: the rest may still be running work on
 * memory about to be freed.  MC_ENOT_PERMITTED when a host function it waits for
 * is one its own worker has not yet run (stream/hostfn.c). */
mc_status_t mc__stream_wait(mc_stream_t *s) {
    mc_status_t rc = wait_point(s->last);

    for (uint32_t i = 0; i < s->n_owed; i++) {
        keep_first_error(&rc, wait_point(s->owed[i]));
    }

    keep_first_error(&rc, wait_hostfn_prefetch(s));
    return rc;
}

/* Wait for a channel for the context-wide wait.  A channel RM has torn down
 * runs nothing more, so it cannot touch memory about to be freed: its fault is
 * its streams' to report, and the rest of the context carries on. */
static mc_status_t wait_live(const mc_channel_t *ch) {
    mc_status_t rc = mc__channel_wait(ch, ch->sema_payload);

    return mc__channel_fault_status(ch) != MC_OK ? MC_OK : rc;
}

mc_status_t mc__ctx_wait_idle(mc_ctx_t *ctx) {
    mc_status_t first = MC_OK;
    mc_pool_t *pool = ctx->pool;

    for (int k = 0; pool != nullptr && k < pool->count; k++) {
        keep_first_error(&first, wait_live(&pool->ch[k]));
    }

    if (ctx->default_stream != nullptr) {
        keep_first_error(&first, wait_hostfn_prefetch(ctx->default_stream));
    }

    for (mc_stream_t *s = ctx->streams; s != nullptr; s = s->next) {
        keep_first_error(&first, wait_hostfn_prefetch(s));
    }

    if (ctx->ext_ops != nullptr) {
        keep_first_error(&first, ctx->ext_ops->wait_idle(ctx));
    }

    return first;
}

int mc__streams_init(mc_ctx_t *ctx) {
    static uint64_t serial_last;
    mc_stream_t *s = calloc(1, sizeof(*s));
    mc_pool_t *pool = ctx->pool;

    if (s == nullptr) {
        return -1;
    }

    ctx->serial = __atomic_add_fetch(&serial_last, 1, __ATOMIC_RELAXED);

    /* The default stream is on each TSG's first channel, as libcuda's null
     * stream is (stream/pool_map). */
    s->ctx = ctx;
    s->id = mc__stream_next_id();
    s->gr = mc__pool_gr(pool, 0);
    s->to_dev = mc__pool_copy(pool, mc__pool_copy_tsg(pool, true), 0);
    s->from_dev = mc__pool_copy(pool, mc__pool_copy_tsg(pool, false), 0);
    ctx->default_stream = s;

    return 0;
}

/* Frees the stream at `link` and unlinks it. */
static void free_stream(mc_stream_t **link) {
    mc_stream_t *stream = *link;

    *link = stream->next;
    free(stream);
}

/* Destroys the stream at `link`; its work maybe still running, as libcuda's destroy does not
 * wait (libcuda-research memory/mem_free_destroy).  Its channels are the pool's and go back
 * to no one (stream/pool_map); its events keep their points; its prefetches and pending frees
 * run without it.  Unless its last point has passed, it stays linked as a NULL-stream peer:
 * libcuda's NULL-stream work waits for a destroyed blocking stream's pending work
 * (libcuda-research stream/destroy_order), until that point retires. */
static void destroy_stream(mc_ctx_t *ctx, mc_stream_t **link) {
    mc_stream_t *stream = *link;

    mc__prefetch_forget(ctx, stream);
    mc__mempool_stream_gone(ctx, stream);
    if (passed(stream->last)) {
        free_stream(link);
    } else {
        stream->destroyed = true;
    }
}

/* Frees the destroyed streams whose last point has passed. */
static void sweep_destroyed(mc_ctx_t *ctx) {
    for (mc_stream_t **link = &ctx->streams; *link != nullptr;) {
        if ((*link)->destroyed && passed((*link)->last)) {
            free_stream(link);
        } else {
            link = &(*link)->next;
        }
    }
}

/* Not through mc_stream_destroy, whose guard refuses a faulted context.  The
 * context is going: each stream's work is waited for first. */
void mc__streams_fini(mc_ctx_t *ctx) {
    while (ctx->streams != nullptr) {
        (void)mc__stream_wait(ctx->streams);
        if (!ctx->streams->destroyed) {
            mc__prefetch_forget(ctx, ctx->streams);
            mc__mempool_stream_gone(ctx, ctx->streams);
        }

        free_stream(&ctx->streams);
    }

    free(ctx->default_stream);
    ctx->default_stream = nullptr;
}

/* No driver call: the stream takes the pool's channels at its first work. */
static mc_status_t stream_new(mc_ctx_t *ctx, unsigned int flags, int priority,
                              mc_stream_t **out_stream) {
    mc_stream_t *s;

    *out_stream = nullptr;
    if (ctx->default_stream == nullptr) {
        return MC_EINTERNAL;
    }

    s = calloc(1, sizeof(*s));
    if (s == nullptr) {
        return MC_EALLOC;
    }

    s->ctx = ctx;
    s->flags = flags;
    s->id = mc__stream_next_id();
    s->attrs[mc__stream_attr_slot(MC_STREAM_ATTR_PRIORITY)].priority =
        mc__stream_clamp_priority(priority);
    s->next = ctx->streams;
    ctx->streams = s;
    *out_stream = s;
    return MC_OK;
}

/* The calling thread's per-thread stream on each context it has used.  Keyed by the context's
 * serial, which no context shares, so an entry for a destroyed context never matches.  An entry
 * is not freed: it is a few bytes per thread and context. */
struct thread_slot {
    uint64_t serial;
    mc_stream_t *stream;
    struct thread_slot *next;
};

static thread_local struct thread_slot *thread_slots;

/* Made at the thread's first use, as a blocking stream with priority 0; no driver call. */
static mc_stream_t *thread_stream(mc_ctx_t *ctx) {
    struct thread_slot *slot;
    mc_stream_t *s;

    for (slot = thread_slots; slot != nullptr; slot = slot->next) {
        if (slot->serial == ctx->serial) {
            return slot->stream;
        }
    }

    if (stream_new(ctx, 0, MC_STREAM_PRIORITY_LEAST, &s) != MC_OK) {
        return nullptr;
    }

    slot = malloc(sizeof(*slot));
    if (slot == nullptr) {
        destroy_stream(ctx, &ctx->streams);
        return nullptr;
    }

    s->per_thread = true;
    *slot = (struct thread_slot){ctx->serial, s, thread_slots};
    thread_slots = slot;
    return s;
}

mc_status_t mc_stream_create(mc_ctx_t *ctx, mc_stream_t **out_stream) {
    MC_CTX_REQUIRED(ctx);

    if (out_stream == nullptr) {
        return MC_EINVAL;
    }

    return stream_new(ctx, 0, MC_STREAM_PRIORITY_LEAST, out_stream);
}

mc_status_t mc_stream_create_with_priority(mc_ctx_t *ctx, unsigned int flags, int priority,
                                           mc_stream_t **out_stream) {
    MC_CTX_REQUIRED(ctx);

    if (out_stream == nullptr || !mc__stream_flags_valid(flags)) {
        return MC_EINVAL;
    }

    return stream_new(ctx, flags, priority, out_stream);
}

/* The stream a call names, the default stream for NULL: MC_EINVAL for a null
 * context or a stream of another one. */
static mc_status_t stream_named(mc_ctx_t *ctx, mc_stream_t *stream, mc_stream_t **out) {
    if (mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    *out = mc__stream_resolve(ctx, stream);
    return *out != nullptr ? MC_OK : MC_EINTERNAL;
}

mc_status_t mc_stream_get_flags(mc_ctx_t *ctx, mc_stream_t *stream, unsigned int *out_flags) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;

    if (out_flags == nullptr) {
        return MC_EINVAL;
    }

    rc = stream_named(ctx, stream, &s);
    if (rc == MC_OK) {
        *out_flags = s->flags;
    }

    return rc;
}

mc_status_t mc_stream_get_priority(mc_ctx_t *ctx, mc_stream_t *stream, int *out_priority) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;

    if (out_priority == nullptr) {
        return MC_EINVAL;
    }

    rc = stream_named(ctx, stream, &s);
    if (rc == MC_OK) {
        *out_priority = s->attrs[mc__stream_attr_slot(MC_STREAM_ATTR_PRIORITY)].priority;
    }

    return rc;
}

mc_status_t mc_stream_get_id(mc_ctx_t *ctx, mc_stream_t *stream, uint64_t *out_id) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;

    if (out_id == nullptr) {
        return MC_EINVAL;
    }

    rc = stream_named(ctx, stream, &s);
    if (rc == MC_OK) {
        *out_id = s->id;
    }

    return rc;
}

mc_status_t mc_stream_get_device(mc_ctx_t *ctx, mc_stream_t *stream, int *out_ordinal) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;

    if (out_ordinal == nullptr) {
        return MC_EINVAL;
    }

    rc = stream_named(ctx, stream, &s);
    if (rc == MC_OK) {
        *out_ordinal = s->ctx->ordinal;
    }

    return rc;
}

mc_status_t mc_stream_get_ctx(mc_ctx_t *ctx, mc_stream_t *stream, mc_ctx_t **out_ctx) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;

    if (out_ctx == nullptr) {
        return MC_EINVAL;
    }

    rc = stream_named(ctx, stream, &s);
    if (rc == MC_OK) {
        *out_ctx = s->ctx;
    }

    return rc;
}

mc_status_t mc_stream_set_attribute(mc_ctx_t *ctx, mc_stream_t *stream, mc_stream_attr_t attr,
                                    const mc_stream_attr_value_t *value) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;
    int slot = mc__stream_attr_slot(attr);

    if (value == nullptr || slot < 0) {
        return MC_EINVAL;
    }

    rc = stream_named(ctx, stream, &s);
    if (rc != MC_OK) {
        return rc;
    }

    s->attrs[slot] = *value;
    if (attr == MC_STREAM_ATTR_PRIORITY) {
        s->attrs[slot].priority = mc__stream_clamp_priority(value->priority);
    }

    return MC_OK;
}

mc_status_t mc_stream_get_attribute(mc_ctx_t *ctx, mc_stream_t *stream, mc_stream_attr_t attr,
                                    mc_stream_attr_value_t *out_value) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;
    int slot = mc__stream_attr_slot(attr);

    if (out_value == nullptr || slot < 0) {
        return MC_EINVAL;
    }

    rc = stream_named(ctx, stream, &s);
    if (rc == MC_OK) {
        *out_value = s->attrs[slot];
    }

    return rc;
}

mc_status_t mc_stream_copy_attributes(mc_ctx_t *ctx, mc_stream_t *dst, mc_stream_t *src) {
    /* With no context both streams must name one: a NULL or special stream on either side is
     * MC_ECONTEXT, as libcuda's INVALID_CONTEXT (stream/null_handles,
     * cuStreamCopyAttributes/no_ctx/ null_dst and null_src); two live streams take the
     * destination's. */
    ctx = mc__stream_ctx(ctx, mc__stream_ctx(nullptr, src) != nullptr ? dst : nullptr);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *d;
    mc_stream_t *s;
    mc_status_t rc;

    rc = stream_named(ctx, dst, &d);
    if (rc != MC_OK) {
        return rc;
    }

    /* A NULL source copies nothing and succeeds, as libcuda's does (libcuda-research
     * stream/attr_null, cuStreamCopyAttributes/null_src). */
    if (src == nullptr) {
        return MC_OK;
    }

    rc = stream_named(ctx, src, &s);
    if (rc == MC_OK) {
        memcpy(d->attrs, s->attrs, sizeof(d->attrs));
    }

    return rc;
}

mc_status_t mc_stream_destroy(mc_ctx_t *ctx, mc_stream_t *stream) {
    /* A NULL stream is INVALID_HANDLE even before cuInit (libcuda-research stream/stream_states).
     */
    if (stream == nullptr) {
        return MC_EHANDLE;
    }

    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t **link;

    if (mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    /* Swept first: a sweep frees nodes, so a link found before it could dangle. */
    sweep_destroyed(ctx);

    /* A special handle names the context's stream, not one to destroy: MC_EHANDLE, as libcuda's
     * INVALID_HANDLE (libcuda-research stream/null_handles, cuStreamDestroy/ctx/legacy, pt); with
     * no context it is MC_ECONTEXT above, as libcuda's INVALID_CONTEXT (no_ctx/legacy, pt). */
    if (mc__stream_special(stream)) {
        return MC_EHANDLE;
    }

    for (link = &ctx->streams; *link != stream; link = &(*link)->next) {
        if (*link == nullptr) {
            return MC_EINVAL;
        }
    }

    if (stream->destroyed) {
        return MC_EINVAL;
    }

    destroy_stream(ctx, link);
    return MC_OK;
}

mc_status_t mc_stream_synchronize(mc_ctx_t *ctx, mc_stream_t *stream) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;

    if (mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    rc = mc__stream_wait(s);
    /* A refused synchronize (its own host function, stream/hostfn.c) gives nothing back. */
    if (rc != MC_ENOT_PERMITTED) {
        /* A synchronize also gives the pool's free chunks back, as libcuda's does. */
        mc__mempool_synchronized(ctx, s);
    }

    return rc;
}

/* MC_OK once `p` has passed, the fault's status if it never will. */
static mc_status_t query_point(mc_point_t p) {
    if (passed(p)) {
        return MC_OK;
    }

    mc_status_t broken = mc__channel_fault_status(p.ch);

    return broken != MC_OK ? broken : MC_ENOTREADY;
}

/* A stream holding only a wait on pending work is not ready, as libcuda's
 * (stream/wait, lone). */
mc_status_t mc_stream_query(mc_ctx_t *ctx, mc_stream_t *stream) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;

    if (mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    rc = query_point(s->last);
    for (uint32_t i = 0; rc == MC_OK && i < s->n_owed; i++) {
        rc = query_point(s->owed[i]);
    }

    if (rc == MC_OK && !mc__hostfn_done(ctx, s->hf_payload)) {
        rc = MC_ENOTREADY;
    }

    return rc == MC_OK ? mc__prefetch_query(s) : rc;
}

mc_status_t mc_event_create(mc_ctx_t *ctx, mc_event_t **out_event, unsigned int flags) {
    MC_CTX_REQUIRED(ctx);
    mc_event_t *ev;

    if (out_event == nullptr) {
        return MC_EINVAL;
    }

    if ((flags & ~(MC_EVENT_BLOCKING_SYNC | MC_EVENT_DISABLE_TIMING | MC_EVENT_INTERPROCESS)) !=
        0) {
        return MC_EINVAL;
    }

    /* INTERPROCESS without DISABLE_TIMING is MC_EINVAL, as libcuda's INVALID_VALUE
     * (stream/stream_claims, cuEventCreate/interprocess_alone); with it, libmc has no IPC. */
    if ((flags & MC_EVENT_INTERPROCESS) != 0 && (flags & MC_EVENT_DISABLE_TIMING) == 0) {
        return MC_EINVAL;
    }

    if ((flags & MC_EVENT_INTERPROCESS) != 0) {
        return MC_EUNSUPPORTED;
    }

    ev = calloc(1, sizeof(*ev));
    if (ev == nullptr) {
        return MC_EALLOC;
    }

    ev->timed = (flags & MC_EVENT_DISABLE_TIMING) == 0;
    if (ev->timed) {
        /* The timing block is made at the first timed event, not at context creation:
         * the context's own calls are libcuda's, and a block made earlier is not. */
        if (mc__timing_init(ctx) != 0) {
            free(ev);
            return MC_EALLOC;
        }

        ev->ts = mc__timing_slot_alloc(ctx);
        if (ev->ts == 0) {
            free(ev);
            return MC_EALLOC;
        }
    }

    ev->ctx = ctx;
    *out_event = ev;
    return MC_OK;
}

/* Drop the completed points from the event's older records. */
static void prune_older(mc_event_t *ev) {
    uint32_t kept = 0;

    for (uint32_t k = 0; k < ev->n_older; k++) {
        if (!mc__channel_retired(ev->older[k].ch, ev->older[k].payload)) {
            ev->older[kept++] = ev->older[k];
        }
    }

    ev->n_older = kept;
}

/* Before a timed event's next record, on channel `ch`, replaces its point, keep the old one
 * while it is pending: its record still writes the event's timing slot, so destroy must hold
 * the slot until it retires.  A channel retires its work in order, so one point per channel
 * is enough, and the old point on `ch` itself is covered by the new record.  shortcut: with
 * MC_EVENT_OLDER channels already pending the host waits for them (a single record, or
 * records on one channel, never do), upgrade by a longer list. */
static void keep_older(mc_event_t *ev, const mc_channel_t *ch) {
    mc_point_t at = ev->at;

    if (at.ch == nullptr || at.ch == ch || mc__channel_retired(at.ch, at.payload)) {
        return;
    }

    for (uint32_t k = 0; k < ev->n_older; k++) {
        if (ev->older[k].ch == at.ch) {
            ev->older[k] = at;
            return;
        }
    }

    prune_older(ev);
    if (ev->n_older == MC_EVENT_OLDER) {
        for (uint32_t k = 0; k < ev->n_older; k++) {
            /* A faulted channel's wait fails and its point never retires: the slot is then
             * held, as an orphan's is, so the status is not needed here. */
            (void)mc__channel_wait(ev->older[k].ch, ev->older[k].payload);
        }

        ev->n_older = 0;
    }

    ev->older[ev->n_older++] = at;
}

/* A destroyed event's slot waits for every record that writes it to retire. */
mc_status_t mc_event_destroy(mc_ctx_t *ctx, mc_event_t *event) {
    /* A NULL event is INVALID_HANDLE even before cuInit (libcuda-research stream/stream_states). */
    if (event == nullptr) {
        return MC_EHANDLE;
    }

    ctx = event_ctx(ctx, event);
    MC_CTX_REQUIRED(ctx);
    mc_point_t pending[MC_EVENT_OLDER + 1];
    uint32_t n = 0;

    if (foreign_event(ctx, event)) {
        return MC_EINVAL;
    }

    if (event->timed) {
        for (uint32_t k = 0; k < event->n_older; k++) {
            pending[n++] = event->older[k];
        }

        if (event->recorded) {
            pending[n++] = event->at;
        }

        mc__timing_slot_free(ctx, event->ts, pending, n);
    }

    free(event);
    return MC_OK;
}

/* A timed record: the stream's waits and a timestamp in one submission, then
 * the event's point, the release that retires it.  The waits are submitted here,
 * so the event carries none (see struct mc_event).  An untimed record (DISABLE_
 * TIMING) does no GPU work: the event takes the stream's point and the waits it
 * still holds, as libcuda's does (libcuda-research stream/wait, lone). */
mc_status_t mc_event_record(mc_ctx_t *ctx, mc_event_t *event, mc_stream_t *stream) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_channel_t *ch;
    uint32_t payload;
    uint32_t *pb;

    /* A NULL event, or an event or stream of another context, is MC_EHANDLE, as libcuda's
     * INVALID_HANDLE (stream/null_handles; stream/stream_claims, other_ctx_event and
     * other_ctx_stream). */
    if (event == nullptr || foreign_event(ctx, event) || mc__stream_foreign(ctx, stream)) {
        return MC_EHANDLE;
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    if (!event->timed) {
        event->at = s->last;
        event->n_waits = s->n_owed;
        for (uint32_t i = 0; i < s->n_owed; i++) {
            event->waits[i] = s->owed[i];
        }

        event->prefetch_cell = s->prefetch_cell;
        event->prefetch_payload = s->prefetch_payload;
        event->hf_payload = s->hf_payload;
        event->recorded = true;
        return MC_OK;
    }

    ch = s->last.ch != nullptr ? (mc_channel_t *)s->last.ch : mc__stream_gr(s);
    if (ch == nullptr) {
        return MC_EINTERNAL;
    }

    keep_older(event, ch);
    pb = mc__stream_begin(s, ch, &payload);
    if (pb == nullptr) {
        return mc__channel_fault_status(ch);
    }

    pb = mc__write_sem_timestamp(pb, ch->subchannel, event->ts);
    pb = mc__write_sem_release(pb, ch->subchannel, ch->sema_gpu_va, payload);
    event->at = (mc_point_t){ch, payload};
    event->n_waits = 0;
    event->prefetch_cell = s->prefetch_cell;
    event->prefetch_payload = s->prefetch_payload;
    event->hf_payload = s->hf_payload;
    event->recorded = true;
    return mc__channel_publish(ch, pb, ctx->vf_doorbell);
}

/* The only flag libmc has is EXTERNAL's, which is for stream capture: libmc has none,
 * so it is refused as libcuda refuses it outside a capture (libcuda-research
 * stream/event, cuEventRecordWithFlags/external). */
mc_status_t mc_event_record_with_flags(mc_ctx_t *ctx, mc_event_t *event, mc_stream_t *stream,
                                       unsigned int flags) {
    if (flags & MC_EVENT_RECORD_EXTERNAL) {
        return MC_EILLEGAL_STATE;
    }

    if (flags != MC_EVENT_RECORD_DEFAULT) {
        return MC_EINVAL;
    }

    return mc_event_record(ctx, event, stream);
}

/* cuEventElapsedTime's status order, measured (libcuda-research stream/event):
 * INVALID_VALUE for a null output, INVALID_HANDLE for a null event or one never
 * recorded, NOT_READY while either record has not completed, else the difference
 * of the two timestamps in ns, in milliseconds.  Null `end` is INVALID_HANDLE
 * too (measured: cuEventElapsedTime/null_end). */
mc_status_t mc_event_elapsed_time(mc_ctx_t *ctx, float *out_ms, mc_event_t *start,
                                  mc_event_t *end) {
    if (start == nullptr || end == nullptr) {
        return MC_EHANDLE;
    }

    ctx = event_ctx(event_ctx(ctx, start), end);
    MC_CTX_REQUIRED(ctx);
    mc_status_t rc;
    uint64_t t0;
    uint64_t t1;

    if (out_ms == nullptr) {
        return MC_EINVAL;
    }

    if (foreign_event(ctx, start) || foreign_event(ctx, end)) {
        return MC_EINVAL;
    }

    if (!start->recorded || !end->recorded || !start->timed || !end->timed) {
        return MC_EHANDLE;
    }

    rc = mc_event_query(ctx, start);
    if (rc == MC_OK) {
        rc = mc_event_query(ctx, end);
    }

    if (rc != MC_OK) {
        return rc;
    }

    t0 = *(volatile uint64_t *)(uintptr_t)(start->ts + 8);
    t1 = *(volatile uint64_t *)(uintptr_t)(end->ts + 8);
    /* Signed, so an end recorded before the start is negative.  libcuda's value there is
     * not measured; this is the difference of the two timer readings. */
    *out_ms = (float)((double)(int64_t)(t1 - t0) / 1e6);
    return MC_OK;
}

mc_status_t mc_event_query(mc_ctx_t *ctx, mc_event_t *event) {
    if (event == nullptr) {
        return MC_EHANDLE;
    }

    ctx = event_ctx(ctx, event);
    MC_CTX_REQUIRED(ctx);
    mc_status_t rc;

    if (foreign_event(ctx, event)) {
        return MC_EINVAL;
    }

    rc = query_point(event->at);
    for (uint32_t i = 0; rc == MC_OK && i < event->n_waits; i++) {
        rc = query_point(event->waits[i]);
    }

    /* An event also waits for the prefetches queued before it, as libcuda's does. */
    if (rc == MC_OK && !mc__prefetch_done(event->prefetch_cell, event->prefetch_payload)) {
        rc = MC_ENOTREADY;
    }

    if (rc == MC_OK && !mc__hostfn_done(event->ctx, event->hf_payload)) {
        rc = MC_ENOTREADY;
    }

    return rc;
}

/* BLOCKING_SYNC is not honoured: libmc spins where libcuda's waiter sleeps (on the
 * A2 the blocking-sync synchronize is 1.82 ms wall and 0.22 ms CPU, measured in
 * cards/stream/cuEventCreate.md); the status is the same, the CPU use is not. */
mc_status_t mc_event_synchronize(mc_ctx_t *ctx, mc_event_t *event) {
    if (event == nullptr) {
        return MC_EHANDLE;
    }

    ctx = event_ctx(ctx, event);
    MC_CTX_REQUIRED(ctx);
    mc_status_t rc;
    mc_status_t status;

    if (foreign_event(ctx, event)) {
        return MC_EINVAL;
    }

    rc = wait_point(event->at);
    for (uint32_t i = 0; i < event->n_waits; i++) {
        keep_first_error(&rc, wait_point(event->waits[i]));
    }

    /* Refused, the event's prefetches may wait for the same count: they are not waited for. */
    status = mc__hostfn_wait(event->ctx, event->hf_payload);
    if (status != MC_OK) {
        return status;
    }

    mc__prefetch_wait_for(event->prefetch_cell, event->prefetch_payload);
    return rc;
}

/* The stream's later work runs after the event: the pool may hand it memory
 * that another stream freed before the event. */
static void remember_wait(mc_stream_t *s, mc_point_t p) {
    size_t n = sizeof(s->waited) / sizeof(s->waited[0]);

    if (p.ch == nullptr) {
        return;
    }

    for (size_t i = 0; i < n; i++) {
        if (s->waited[i].ch == p.ch) {
            if ((int32_t)(p.payload - s->waited[i].payload) > 0) {
                s->waited[i].payload = p.payload;
            }

            return;
        }
    }

    s->waited[s->waited_next % n] = p;
    s->waited_next++;
}

/* The stream's next submission waits for `p`; with no room left for it, the
 * waits held so far are submitted first. */
static mc_status_t owe(mc_stream_t *s, mc_point_t p) {
    mc_point_t ignored;
    mc_status_t rc;

    if (passed(p) || mc__stream_owe(s, p.ch, p.payload)) {
        return MC_OK;
    }

    rc = mc__stream_point(s, &ignored);
    if (rc == MC_OK && !mc__stream_owe(s, p.ch, p.payload)) {
        rc = MC_EINTERNAL;
    }

    return rc;
}

/* Submits nothing: the wait becomes an acquire at the head of the stream's
 * next submission, as libcuda's does (stream/wait, stream/pool_map). */
mc_status_t mc_stream_wait_event(mc_ctx_t *ctx, mc_stream_t *stream, mc_event_t *event) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    mc_status_t rc;

    /* A NULL event is MC_EHANDLE, as libcuda's INVALID_HANDLE (stream/null_handles). */
    if (event == nullptr) {
        return MC_EHANDLE;
    }

    if (foreign_event(ctx, event) || mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    /* The host functions the event waits for: one cell per context, so the largest count
     * stands for them all, and the stream's next submission acquires it. */
    if (event->hf_payload > s->hf_payload) {
        s->hf_payload = event->hf_payload;
        s->hf_unacquired = true;
    }

    remember_wait(s, event->at);
    rc = owe(s, event->at);
    for (uint32_t i = 0; rc == MC_OK && i < event->n_waits; i++) {
        remember_wait(s, event->waits[i]);
        rc = owe(s, event->waits[i]);
    }

    return rc;
}
