/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * per_thread.c — libmc's twin of the research probe of the same name, with the
 * same labels: MC_STREAM_PER_THREAD (libcuda's CU_STREAM_PER_THREAD), its
 * ordering against the NULL stream, a blocking and a non-blocking stream, and
 * against another thread's per-thread stream; its first use; whether it survives
 * its thread's exit; and what context destroy does with it.
 *
 *   CU_STREAM_PER_THREAD          -> MC_STREAM_PER_THREAD
 *   cuStreamGetId(PER_THREAD)     -> mc_stream_get_id(MC_STREAM_PER_THREAD)
 *   cuMemsetD32Async(A, 1, 2 GiB) -> mc_launch_kernel of `fill` (libmc has no memset;
 *                                    as blocking_order.c, a fill and a memset are the
 *                                    same operation here).  Built only where nvcc builds
 *                                    the `fill` kernel (tests/CMakeLists.txt).
 *   cuMemsetD32Async(tiny)        -> mc_memcpy_async of 4 bytes of 3
 *   cuMemcpyHtoDAsync             -> mc_memcpy_async
 *   cuCtxSynchronize              -> mc_stream_synchronize on the NULL and blocking
 *                                    streams, and mc_event_synchronize on the events
 *                                    the workers recorded on their per-thread streams
 *                                    (a per-thread stream is not reachable from another
 *                                    thread: an untimed event takes its point)
 *   cuCtxSetCurrent/PopCurrent    -> nothing: libmc's calls name their context
 *   cuCtxDestroy                  -> mc_fini
 */

#define _POSIX_C_SOURCE 200809L

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <kern_cubins.h> /* generated per architecture (tests/CMakeLists.txt) */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BIG ((size_t)2 << 30)
#define TAIL (64u * 1024u)
#define THREADS 256
#define ROUNDS 3
#define MAX_EVENTS 64

enum sel {
    S_NULL,
    S_BLK,
    S_NB,
    S_PT
};

enum op {
    O_BIG,
    O_TAIL_H2D,
    O_TINY
};

struct job {
    mc_ctx_t *ctx;
    enum sel s;
    enum op o;
    const char *label;
    bool record; /* the worker records an event on its stream when it is done */
};

static mc_ctx_t *ctx;
static void *big;
static uint32_t *pin_src; /* TAIL bytes of 2: the tail's H2D source */
static mc_module_t *mod;
static mc_function_t *fill;
static uint32_t *pin_three; /* 4 bytes of 3: the tiny write */
static uint32_t *scratch;
static mc_stream_t *blk;
static mc_stream_t *nb;

/* The events the workers recorded: the main thread's context synchronize waits for them. */
static mc_event_t *events[MAX_EVENTS];
static int n_events;

static mc_stream_t *stream_of(enum sel s) {
    switch (s) {
    case S_NULL:
        return nullptr;
    case S_BLK:
        return blk;
    case S_NB:
        return nb;
    case S_PT:
        return MC_STREAM_PER_THREAD;
    }

    return nullptr;
}

/* Submit one operation on the selected stream, from the calling thread. */
static void submit(mc_ctx_t *c, const char *label, enum op o, enum sel s) {
    mc_stream_t *st = stream_of(s);
    void *tail = (char *)big + BIG - TAIL;

    PARITY_SECTION(label) {
        switch (o) {
        case O_BIG: {
            int one = 1;
            void *p = big;
            void *args[] = {&p, &one};

            PARITY_CHECK(mc_launch_kernel(fill, (uint32_t)(BIG / 4 / THREADS), 1, 1, THREADS, 1, 1,
                                          0, st, args) == MC_OK);
        } break;
        case O_TAIL_H2D:
            PARITY_CHECK(mc_memcpy_async(c, tail, pin_src, TAIL, st) == MC_OK);
            break;
        case O_TINY:
            PARITY_CHECK(mc_memcpy_async(c, tail, pin_three, sizeof(uint32_t), st) == MC_OK);
            break;
        }
    }
}

static void record_done(mc_ctx_t *c, enum sel s) {
    mc_event_t *ev = nullptr;

    PARITY_CHECK(n_events < MAX_EVENTS);
    PARITY_CHECK(mc_event_create(c, &ev, MC_EVENT_DISABLE_TIMING) == MC_OK);
    PARITY_CHECK(mc_event_record(c, ev, stream_of(s)) == MC_OK);
    events[n_events++] = ev;
}

static void *worker(void *arg) {
    struct job *j = arg;
    uint64_t id = 0;

    if (j->s == S_PT) {
        PARITY_CHECK(mc_stream_get_id(j->ctx, MC_STREAM_PER_THREAD, &id) == MC_OK);
        printf("pt/id/%s -> %llu\n", j->label, (unsigned long long)id);
    }

    submit(j->ctx, j->label, j->o, j->s);
    if (j->record) {
        record_done(j->ctx, j->s);
    }

    return nullptr;
}

/* Run the operation on a worker thread and wait for the thread to exit. */
static void on_worker(const char *label, enum op o, enum sel s, mc_ctx_t *c, bool record) {
    struct job j = {c, s, o, label, record};
    pthread_t th;

    PARITY_CHECK(pthread_create(&th, nullptr, worker, &j) == 0);
    PARITY_CHECK(pthread_join(th, nullptr) == 0);
}

/* cuCtxSynchronize: the NULL and blocking streams, the main thread's per-thread
 * stream, and every event the workers left behind. */
static void ctx_sync(void) {
    PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, blk) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, nb) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, MC_STREAM_PER_THREAD) == MC_OK);
    for (int i = 0; i < n_events; i++) {
        PARITY_CHECK(mc_event_synchronize(ctx, events[i]) == MC_OK);
    }
}

static void race(const char *name, enum sel a, enum sel b, int b_on_worker, int a_on_worker) {
    char label[160];

    for (int r = 0; r < ROUNDS; r++) {
        unsigned v = 0;
        char res[160];

        ctx_sync();
        snprintf(label, sizeof(label), "pt/%s/r%d/A", name, r);
        if (a_on_worker) {
            on_worker(label, O_BIG, a, ctx, true);
        } else {
            submit(ctx, label, O_BIG, a);
        }

        snprintf(label, sizeof(label), "pt/%s/r%d/B", name, r);
        if (b_on_worker) {
            on_worker(label, O_TAIL_H2D, b, ctx, true);
        } else {
            submit(ctx, label, O_TAIL_H2D, b);
        }

        ctx_sync();
        PARITY_CHECK(mc_memcpy(ctx, scratch, (char *)big + BIG - 4, sizeof(uint32_t)) == MC_OK);
        v = scratch[0];
        snprintf(res, sizeof(res), "pt/%s/r%d", name, r);
        PARITY_RESULT(res, "%s", v == 2 ? "B after A" : "B before A");
    }
}

/* First use of the per-thread stream on the main thread, and its id. */
static void first_use_main(void) {
    uint64_t id = 0;

    submit(ctx, "pt/first_use/main", O_TINY, S_PT);
    PARITY_CHECK(mc_stream_get_id(ctx, MC_STREAM_PER_THREAD, &id) == MC_OK);
    printf("pt/id/main -> %llu\n", (unsigned long long)id);
    ctx_sync();
}

int main(void) {
    mc_ctx_t *c2 = nullptr;
    struct job j;
    pthread_t th;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, BIG, &big) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, TAIL, (void **)&pin_src) == MC_OK);
    PARITY_CHECK(mc_module_load_data(ctx, PARITY_CUBIN(ctx, kern), &mod) == MC_OK);
    PARITY_CHECK(mc_module_get_function(mod, "fill", &fill) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, 4096, (void **)&pin_three) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, 4096, (void **)&scratch) == MC_OK);
    for (unsigned i = 0; i < TAIL / 4; i++) {
        pin_src[i] = 2;
    }

    pin_three[0] = 3;
    PARITY_CHECK(mc_stream_create(ctx, &blk) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &nb) == MC_OK);

    first_use_main();

    /* First use on a worker, and two workers: distinct ids? */
    {
        j.ctx = ctx;
        j.s = S_PT;
        j.o = O_TINY;
        j.label = "pt/first_use/worker";
        j.record = false;
        PARITY_CHECK(pthread_create(&th, nullptr, worker, &j) == 0);
        PARITY_CHECK(pthread_join(th, nullptr) == 0);
        on_worker("pt/first_use/worker2", O_TINY, S_PT, ctx, false);
    }

    ctx_sync();

    /* The per-thread stream against the NULL stream, both ways. */
    race("null_then_pt", S_NULL, S_PT, 1, 0);
    race("pt_then_null", S_PT, S_NULL, 0, 1);

    /* Against a blocking and a non-blocking stream, both ways. */
    race("blk_then_pt", S_BLK, S_PT, 1, 0);
    race("pt_then_blk", S_PT, S_BLK, 0, 1);
    race("nb_then_pt", S_NB, S_PT, 1, 0);
    race("pt_then_nb", S_PT, S_NB, 0, 1);

    /* Two workers' per-thread streams. */
    race("pt_then_pt_two_threads", S_PT, S_PT, 1, 1);

    /* The main thread's per-thread stream against the NULL stream. */
    race("main_pt_then_null", S_PT, S_NULL, 0, 0);
    race("main_null_then_pt", S_NULL, S_PT, 0, 0);

    /* Survives its thread's exit: a worker queues 2 GiB of per-thread work and
     * exits; the main thread synchronizes the context and reads the tail. */
    ctx_sync();
    on_worker("pt/survive/A", O_BIG, S_PT, ctx, true);
    PARITY_SECTION("pt/survive/sync") {
        ctx_sync();
    }

    {
        unsigned v = 0;

        PARITY_CHECK(mc_memcpy(ctx, scratch, (char *)big + BIG - 4, sizeof(uint32_t)) == MC_OK);
        v = scratch[0];
        printf("pt/survive/tail -> %u\n", v);
        PARITY_RESULT("pt/survive/tail_is_A", "%s", v == 1 ? "A completed" : "A not completed");
    }

    /* A worker started after the first exited: which id and channel? */
    on_worker("pt/after_exit/worker", O_TINY, S_PT, ctx, true);
    ctx_sync();

    /* A second context: its worker uses the per-thread stream, the worker
     * exits, and the context is destroyed from the main thread. */
    PARITY_CHECK(parity_mc_init(&c2) == MC_OK);
    on_worker("pt/ctx_destroy/worker", O_TINY, S_PT, c2, false);
    PARITY_SECTION("pt/ctx_destroy/destroy") {
        mc_status_t rc = mc_fini(c2);
        PARITY_RESULT("pt/ctx_destroy/status", "%s", parity_mc_status(rc));
    }

    ctx_sync();
    PARITY_CHECK(mc_stream_destroy(ctx, nb) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, blk) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big) == MC_OK);
    PARITY_CHECK(mc_module_unload(mod) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
