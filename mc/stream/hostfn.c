/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/hostfn.c — host functions (mc_launch_host_func) and stream callbacks
 * (mc_stream_add_callback), as libcuda runs them (libcuda-research
 * cards/stream/cuLaunchHostFunc.md, NVIDIA A2, 615.71.09).
 *
 * A host function is a release on the stream's channel, at the position after
 * the stream's work so far.  Each context has one worker thread, made at its
 * first launch, which takes the functions in the order they were launched: it
 * waits for the release, runs the function, and then writes the count of
 * functions finished to the context's completion cell.  The stream's later work
 * acquires that cell before it runs, so it waits for the function to return.
 * Every stream of a context shares the worker, so their functions do not overlap.
 *
 * Calls from inside a function: libcuda refuses context calls (allocation,
 * CUcontext queries) and a synchronize of the function's own stream, which
 * would wait for the function itself.  Here the worker sets a thread-local
 * flag, keyed to its context, while it runs a function, and the refused calls
 * check it.  A wait from the worker for a count it has not produced (its own
 * function's, or a later one's) cannot end, so mc__hostfn_wait refuses it with
 * MC_ENOT_PERMITTED; that covers the own-stream synchronize, an event recorded
 * after the launch, and a stream waiting on such an event.  mc_fini and the
 * primary context's release from a function are refused the same way, and so
 * are the allocations and registration libcuda refuses from one (measured, see
 * the card) and mc_free of non-pool memory (cuMemFree, measured).
 *
 * Unmeasured, chosen here: after a channel fault the function is not run
 * (libcuda's behaviour is not measured: a sticky error needs a context reset,
 * not repeated in the probes), and a callback is given the fault's status.  A
 * callback's own synchronize refuses as a function's does; libcuda's callback
 * case is not probed.
 *
 * Unmeasured: a function that synchronizes another stream whose function is queued behind it on the
 * same context is refused (MC_ENOT_PERMITTED), where libcuda's behaviour is not measured; a
 * function touching a stream the caller submits on at the same time is not locked against it (see
 * the card's design).
 *
 * Threads: the caller thread makes the launches and the queries.  The worker
 * reads its queue under `lock`, and the count it issues.  A function that calls
 * back into the library runs on the worker and uses the same entry points as
 * any caller thread (see the card's Differences).
 */

#include "stream/hostfn.h"

#include "channel/sync.h"
#include "stream/prefetch.h"
#include "stream/stream.h"

#include <mc/mc.h>
#include <mc/mc_stream.h>

#include <pthread.h>
#include <stdlib.h>

/* One launch: a function or a callback, the handle it was launched on, and the
 * release it waits for (ch at payload). */
typedef struct item {
    struct item *next;
    /* A callback's argument, as the caller gave it (NULL, a special handle, or the stream);
     * never dereferenced here. */
    mc_stream_t *handle;
    bool callback;
    mc_host_fn_t fn;
    mc_stream_callback_t cb;
    void *user_data;
    const mc_channel_t *ch;
    uint32_t payload;
    uint32_t count; /* the function's number, which the worker stores once it returns */
} item_t;

struct mc_hostfn {
    mc_ctx_t *owner;         /* the context whose worker this is */
    volatile uint32_t *cell; /* set once, by the first launch */
    pthread_mutex_t lock;
    pthread_cond_t wake;     /* signalled under `lock` when an item is queued or on stop */
    item_t *head;            /* lock */
    item_t *tail;            /* lock */
    uint32_t issued;         /* lock: the count of the last item queued */
    bool stop;               /* lock */
    pthread_t thread;
};

volatile uint32_t *mc__hostfn_cell(const mc_ctx_t *ctx) {
    return ctx->hostfn != nullptr ? ctx->hostfn->cell : nullptr;
}

bool mc__hostfn_done(const mc_ctx_t *ctx, uint32_t payload) {
    return payload == 0 || mc__prefetch_done(mc__hostfn_cell(ctx), payload);
}

mc_status_t mc__hostfn_wait(const mc_ctx_t *ctx, uint32_t payload) {
    volatile uint32_t *cell = mc__hostfn_cell(ctx);

    if (payload == 0 || cell == nullptr) {
        return MC_OK;
    }

    /* On the worker, the cell advances only when the running function returns, so a
     * count above it is one this wait can never see. */
    if (mc__ctx_on_worker(ctx) && (int32_t)(payload - *cell) > 0) {
        return MC_ENOT_PERMITTED;
    }

    mc__prefetch_wait_for(cell, payload);
    return MC_OK;
}

/* Run one item on the worker: its release first, then the function, or the
 * callback with the status of the wait. */
static void run(mc_ctx_t *owner, item_t *it) {
    mc_status_t st = mc__channel_wait(it->ch, it->payload);

    mc__ctx_set_on_worker(owner, true);
    if (it->callback) {
        it->cb(it->handle, st, it->user_data);
    } else if (st == MC_OK) {
        it->fn(it->user_data);
    }

    mc__ctx_set_on_worker(owner, false);
}

static void *work(void *arg) {
    struct mc_hostfn *hf = arg;

    for (;;) {
        pthread_mutex_lock(&hf->lock);
        while (hf->head == nullptr && !hf->stop) {
            pthread_cond_wait(&hf->wake, &hf->lock);
        }

        item_t *it = hf->head;
        if (it == nullptr) {
            pthread_mutex_unlock(&hf->lock);
            return nullptr;
        }

        hf->head = it->next;
        if (hf->head == nullptr) {
            hf->tail = nullptr;
        }

        pthread_mutex_unlock(&hf->lock);

        run(hf->owner, it);
        *hf->cell = it->count;
        free(it);
    }
}

/* The context's worker, made on its first launch.  nullptr if it cannot be made. */
static struct mc_hostfn *hostfn_make(mc_ctx_t *ctx) {
    struct mc_hostfn *hf = ctx->hostfn;

    if (hf != nullptr) {
        return hf;
    }

    volatile uint32_t *cell = mc__prefetch_take_cell(ctx);
    if (cell == nullptr) {
        return nullptr;
    }

    hf = calloc(1, sizeof(*hf));
    if (hf == nullptr) {
        return nullptr;
    }

    hf->owner = ctx;
    hf->cell = cell;
    *cell = 0;
    pthread_mutex_init(&hf->lock, nullptr);
    pthread_cond_init(&hf->wake, nullptr);
    if (pthread_create(&hf->thread, nullptr, work, hf) != 0) {
        pthread_cond_destroy(&hf->wake);
        pthread_mutex_destroy(&hf->lock);
        free(hf);
        return nullptr;
    }

    ctx->hostfn = hf;
    return hf;
}

/* Launch `it` in `s`: release the stream's position, queue the item behind the
 * worker's earlier ones, and make the stream's later work wait for its count.  The
 * stream's count is set before the item is queued, so the worker running it sees the
 * count its own stream holds. */
static mc_status_t submit(mc_ctx_t *ctx, mc_stream_t *s, item_t *it) {
    struct mc_hostfn *hf = hostfn_make(ctx);
    mc_point_t at;
    mc_status_t rc;

    if (hf == nullptr) {
        free(it);
        return MC_EINTERNAL;
    }

    rc = mc__stream_release(s, &at);
    if (rc != MC_OK) {
        free(it);
        return rc;
    }

    it->ch = at.ch;
    it->payload = at.payload;

    pthread_mutex_lock(&hf->lock);
    it->count = ++hf->issued;
    /* The count only grows, so a later function's covers the earlier ones; the
     * stream's next submission waits for the largest it holds. */
    s->hf_payload = it->count;
    s->hf_unacquired = true;
    if (hf->tail == nullptr) {
        hf->head = it;
    } else {
        hf->tail->next = it;
    }

    hf->tail = it;
    pthread_cond_signal(&hf->wake);
    pthread_mutex_unlock(&hf->lock);
    return MC_OK;
}

mc_status_t mc_launch_host_func(mc_ctx_t *ctx, mc_stream_t *stream, mc_host_fn_t fn,
                                void *user_data) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    item_t *it;

    if (mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    /* libcuda accepts a NULL function and runs nothing (libcuda-research
     * stream/host_func_refuse). */
    if (fn == nullptr) {
        return MC_OK;
    }

    it = calloc(1, sizeof(*it));
    if (it == nullptr) {
        return MC_EALLOC;
    }

    it->fn = fn;
    it->user_data = user_data;
    it->handle = stream;
    return submit(ctx, s, it);
}

mc_status_t mc_stream_add_callback(mc_ctx_t *ctx, mc_stream_t *stream,
                                   mc_stream_callback_t callback, void *user_data,
                                   unsigned int flags) {
    ctx = mc__stream_ctx(ctx, stream);
    MC_CTX_REQUIRED(ctx);
    mc_stream_t *s;
    item_t *it;

    /* flags is reserved and must be 0; nothing is queued for a bad call, as libcuda's
     * (libcuda-research stream/host_func, cuStreamAddCallback/flags_1). */
    if (callback == nullptr || flags != 0 || mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    it = calloc(1, sizeof(*it));
    if (it == nullptr) {
        return MC_EALLOC;
    }

    it->callback = true;
    it->cb = callback;
    it->user_data = user_data;
    it->handle = stream;
    return submit(ctx, s, it);
}

void mc__hostfn_fini(mc_ctx_t *ctx) {
    struct mc_hostfn *hf = ctx->hostfn;

    if (hf == nullptr) {
        return;
    }

    pthread_mutex_lock(&hf->lock);
    hf->stop = true;
    pthread_cond_signal(&hf->wake);
    pthread_mutex_unlock(&hf->lock);

    pthread_join(hf->thread, nullptr);
    pthread_cond_destroy(&hf->wake);
    pthread_mutex_destroy(&hf->lock);
    free(hf);
    ctx->hostfn = nullptr;
}
