/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * blocking_order.c — libmc's twin of the research probe of the same name, with
 * the same labels, phases and rounds: how a blocking stream, a non-blocking
 * stream, the NULL stream and MC_STREAM_LEGACY order their work.
 *
 *   cuMemAlloc                 -> mc_malloc_device (the 2 GiB buffer)
 *   cuMemAllocHost             -> mc_malloc_host (pinned host buffers, per phase)
 *   cuStreamCreate(DEFAULT)    -> mc_stream_create (blocking)
 *   cuStreamCreate(NON_BLOCKING) -> mc_stream_create_with_priority(NON_BLOCKING, 0)
 *   CU_STREAM_LEGACY (0x1)     -> MC_STREAM_LEGACY
 *   NULL stream                -> nullptr
 *   cuMemsetD32Async           -> mc_launch_kernel of `fill` (libmc has no memset: a
 *                                 memset and a kernel are the same operation here)
 *   cuLaunchKernel(fill)       -> mc_launch_kernel of `fill`
 *   cuMemcpyHtoDAsync/DtoHAsync -> mc_memcpy_async (pinned host buffers)
 *   cuMemcpyDtoH (synchronous) -> mc_memcpy
 *   cuStreamSynchronize/Query  -> mc_stream_synchronize/mc_stream_query
 *   cuCtxSynchronize           -> mc_stream_synchronize on the NULL stream and on every
 *                                 stream the phase made (libmc has no context synchronize)
 *
 * The probe's cuMemsetD32 (synchronous, on the NULL stream) is a fill and a
 * mc_stream_synchronize.  The kernel and memset races are the same race here.
 * Built only where nvcc builds the `fill` kernel (tests/CMakeLists.txt).
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <kern_cubins.h> /* generated per architecture (tests/CMakeLists.txt) */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define BIG ((size_t)2 << 30) /* 2 GiB: a fill of this runs for milliseconds */
#define TAIL (64u * 1024u)
#define ROUNDS 3
#define THREADS 256
#define MAX_LIVE 16

enum op {
    MEMSET,
    KERNEL,
    H2D,
    D2H
};

static mc_ctx_t *ctx;
static mc_module_t *mod;
static mc_function_t *fill;
static void *big;
static uint32_t *pin_src;
static uint32_t *pin_dst;
static uint32_t *scratch;

/* The phase's streams, for the context-wide synchronize. */
static mc_stream_t *live[MAX_LIVE];
static int n_live;

static double now_ms(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static mc_stream_t *track(mc_stream_t *s) {
    live[n_live++] = s;
    return s;
}

static void untrack(mc_stream_t *s) {
    for (int i = 0; i < n_live; i++) {
        if (live[i] == s) {
            live[i] = live[--n_live];
            return;
        }
    }
}

/* cuCtxSynchronize: the NULL stream and every stream of the phase. */
static void ctx_sync(void) {
    PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
    for (int i = 0; i < n_live; i++) {
        PARITY_CHECK(mc_stream_synchronize(ctx, live[i]) == MC_OK);
    }
}

static void enter_ctx(void) {
    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_module_load_data(ctx, PARITY_CUBIN(ctx, kern), &mod) == MC_OK);
    PARITY_CHECK(mc_module_get_function(mod, "fill", &fill) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, BIG, &big) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, TAIL, (void **)&pin_src) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, TAIL, (void **)&pin_dst) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, 4096, (void **)&scratch) == MC_OK);
    for (unsigned i = 0; i < TAIL / 4; i++) {
        pin_src[i] = 2;
    }

    n_live = 0;
}

static void leave_ctx(void) {
    ctx_sync();
    PARITY_CHECK(mc_free(ctx, big) == MC_OK);
    PARITY_CHECK(mc_module_unload(mod) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
}

/* A `fill` of `n` dwords of `value` at `p` on `s` (nullptr: the NULL stream). */
static void fill_on(mc_stream_t *s, void *p, int value, size_t n) {
    int v = value;
    void *args[] = {&p, &v};

    PARITY_CHECK(mc_launch_kernel(fill, (uint32_t)(n / THREADS), 1, 1, THREADS, 1, 1, 0, s, args) ==
                 MC_OK);
}

/* Bind a stream to its channel: its first work, a 64 KiB fill, synchronized. */
static void touch(const char *label, mc_stream_t *s) {
    PARITY_SECTION(label) {
        fill_on(s, (char *)big + BIG - TAIL, 0, TAIL / 4);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
}

/* One race: A (a 256 MiB fill of 1) then B (writes or reads the last 64 KiB). */
static void race(const char *name, enum op kind, mc_stream_t *a, mc_stream_t *b) {
    char label[160];

    for (int r = 0; r < ROUNDS; r++) {
        void *last = (char *)big + BIG - TAIL;
        char res[160];
        unsigned v = 0;

        ctx_sync();
        if (kind == D2H) {
            fill_on(nullptr, last, 0, TAIL / 4);
            PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
        }

        snprintf(label, sizeof(label), "race/%s/r%d/A", name, r);
        PARITY_SECTION(label) {
            fill_on(a, big, 1, BIG / 4);
        }

        snprintf(label, sizeof(label), "race/%s/r%d/B", name, r);
        PARITY_SECTION(label) {
            switch (kind) {
            case MEMSET:
            case KERNEL:
                fill_on(b, last, 2, TAIL / 4);
                break;
            case H2D:
                PARITY_CHECK(mc_memcpy_async(ctx, last, pin_src, TAIL, b) == MC_OK);
                break;
            case D2H:
                PARITY_CHECK(mc_memcpy_async(ctx, pin_dst, last, TAIL, b) == MC_OK);
                break;
            }
        }

        ctx_sync();
        if (kind == D2H) {
            v = pin_dst[0];
            snprintf(res, sizeof(res), "race/%s/r%d", name, r);
            PARITY_RESULT(res, "%s", v == 1 ? "B after A" : "B before A");
        } else {
            PARITY_CHECK(mc_memcpy(ctx, scratch, (char *)big + BIG - 4, sizeof(uint32_t)) == MC_OK);
            v = scratch[0];
            snprintf(res, sizeof(res), "race/%s/r%d", name, r);
            PARITY_RESULT(res, "%s", v == 2 ? "B after A" : "B before A");
        }

        printf("race/%s/r%d -> tail %u\n", name, r, v);
    }
}

/* Q6: does cuStreamSynchronize and cuStreamQuery on an empty stream wait for
 * NULL-stream work queued before it? */
static void sync_probe(const char *name, mc_stream_t *s) {
    char label[160];

    for (int r = 0; r < ROUNDS; r++) {
        double t0;
        double t1;
        mc_status_t q;

        ctx_sync();
        snprintf(label, sizeof(label), "sync/%s/r%d/null_big", name, r);
        t0 = now_ms();
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 3, BIG / 4);
        }

        printf("sync/%s/r%d null memset call %.3f ms\n", name, r, now_ms() - t0);
        q = mc_stream_query(ctx, s);
        snprintf(label, sizeof(label), "sync/%s/r%d/query", name, r);
        PARITY_RESULT(label, "%s", parity_mc_status(q));
        t0 = now_ms();
        snprintf(label, sizeof(label), "sync/%s/r%d/synchronize", name, r);
        PARITY_SECTION(label) {
            PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
        }

        t1 = now_ms();
        printf("sync/%s/r%d synchronize %.3f ms\n", name, r, t1 - t0);
        ctx_sync();
    }
}

static mc_stream_t *make_blocking(void) {
    mc_stream_t *s = nullptr;

    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    return track(s);
}

static mc_stream_t *make_nonblocking(void) {
    mc_stream_t *s = nullptr;

    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &s) == MC_OK);
    return track(s);
}

static void destroy_stream(mc_stream_t *s) {
    untrack(s);
    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
}

static void phase_base(void) {
    mc_stream_t *blk;
    mc_stream_t *nb;
    mc_stream_t *blk2;

    enter_ctx();
    blk = make_blocking();
    nb = make_nonblocking();
    blk2 = make_blocking();
    touch("touch/base/blk", blk);
    touch("touch/base/nb", nb);
    touch("touch/base/blk2", blk2);

    race("base/memset/blk", MEMSET, nullptr, blk);
    race("base/memset/nb", MEMSET, nullptr, nb);
    race("base/kernel/blk", KERNEL, nullptr, blk);
    race("base/kernel/nb", KERNEL, nullptr, nb);
    race("base/h2d/blk", H2D, nullptr, blk);
    race("base/h2d/nb", H2D, nullptr, nb);
    race("base/d2h/blk", D2H, nullptr, blk);
    race("base/d2h/nb", D2H, nullptr, nb);
    race("base/reverse/blk", MEMSET, blk, nullptr);
    race("base/reverse/nb", MEMSET, nb, nullptr);
    race("base/two_blk", MEMSET, blk, blk2);
    race("base/two_blk_rev", MEMSET, blk2, blk);
    race("base/reverse_h2d/blk", H2D, blk, nullptr);
    race("base/reverse_h2d/nb", H2D, nb, nullptr);
    race("base/two_blk_h2d", H2D, blk, blk2);
    race("base/two_blk_rev_h2d", H2D, blk2, blk);

    sync_probe("base/blk", blk);
    sync_probe("base/nb", nb);

    destroy_stream(blk2);
    destroy_stream(nb);
    destroy_stream(blk);
    leave_ctx();
}

static void phase_creation_rev(void) {
    mc_stream_t *nb;
    mc_stream_t *blk;

    enter_ctx();
    nb = make_nonblocking();
    blk = make_blocking();
    touch("touch/creation_rev/nb", nb);
    touch("touch/creation_rev/blk", blk);

    race("creation_rev/memset/blk", MEMSET, nullptr, blk);
    race("creation_rev/memset/nb", MEMSET, nullptr, nb);
    race("creation_rev/d2h/blk", D2H, nullptr, blk);
    race("creation_rev/reverse/blk", MEMSET, blk, nullptr);
    race("creation_rev/h2d/blk", H2D, nullptr, blk);
    race("creation_rev/h2d/nb", H2D, nullptr, nb);

    destroy_stream(blk);
    destroy_stream(nb);
    leave_ctx();
}

/* Seven non-blocking streams take 0x3 to 0x9; the eighth wraps to the NULL
 * stream's channel (0x2 in pool_pick).  `blocking` picks its flag. */
static void phase_same(const char *phase, bool blocking) {
    mc_stream_t *dummy[7];
    mc_stream_t *s8;
    char label[64];

    enter_ctx();
    for (int i = 0; i < 7; i++) {
        dummy[i] = make_nonblocking();
        snprintf(label, sizeof(label), "touch/%s/dummy%d", phase, i);
        touch(label, dummy[i]);
    }

    s8 = blocking ? make_blocking() : make_nonblocking();
    snprintf(label, sizeof(label), "touch/%s/s8", phase);
    touch(label, s8);

    snprintf(label, sizeof(label), "%s/memset/null_first", phase);
    race(label, MEMSET, nullptr, s8);
    snprintf(label, sizeof(label), "%s/reverse", phase);
    race(label, MEMSET, s8, nullptr);
    snprintf(label, sizeof(label), "%s/kernel", phase);
    race(label, KERNEL, nullptr, s8);
    snprintf(label, sizeof(label), "%s/h2d", phase);
    race(label, H2D, nullptr, s8);
    snprintf(label, sizeof(label), "%s/reverse_h2d", phase);
    race(label, H2D, s8, nullptr);

    destroy_stream(s8);
    for (int i = 0; i < 7; i++) {
        destroy_stream(dummy[i]);
    }

    leave_ctx();
}

static void phase_legacy(void) {
    mc_stream_t *blk;
    mc_stream_t *nb;
    mc_stream_t *leg = MC_STREAM_LEGACY;

    enter_ctx();
    blk = make_blocking();
    nb = make_nonblocking();
    touch("touch/legacy/blk", blk);
    touch("touch/legacy/nb", nb);
    touch("touch/legacy/legacy", leg);

    race("legacy/null_then_legacy", MEMSET, nullptr, leg);
    race("legacy/legacy_then_null", MEMSET, leg, nullptr);
    race("legacy/legacy_then_blk", MEMSET, leg, blk);
    race("legacy/blk_then_legacy", MEMSET, blk, leg);
    race("legacy/legacy_then_nb", MEMSET, leg, nb);
    race("legacy/nb_then_legacy", MEMSET, nb, leg);
    race("legacy/h2d/null_then_legacy", H2D, nullptr, leg);
    race("legacy/h2d/legacy_then_null", H2D, leg, nullptr);
    race("legacy/h2d/legacy_then_blk", H2D, leg, blk);
    race("legacy/h2d/blk_then_legacy", H2D, blk, leg);
    race("legacy/h2d/legacy_then_nb", H2D, leg, nb);
    race("legacy/h2d/nb_then_legacy", H2D, nb, leg);

    destroy_stream(nb);
    destroy_stream(blk);
    leave_ctx();
}

/* Which submissions carry a semaphore acquire on the NULL stream?  Only the
 * trace answers this; each variant is one submission after the NULL work. */
static void phase_acq(void) {
    mc_stream_t *blk;
    mc_stream_t *nb;
    mc_stream_t *blk2;

    enter_ctx();
    blk = make_blocking();
    nb = make_nonblocking();
    blk2 = make_blocking();
    touch("touch/acq/blk", blk);
    touch("touch/acq/nb", nb);
    touch("touch/acq/blk2", blk2);

    for (int r = 0; r < ROUNDS; r++) {
        char label[160];

        /* (1) a short NULL fill, then the blocking stream at once. */
        ctx_sync();
        snprintf(label, sizeof(label), "acq/short_null_then_blk/r%d/null", r);
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 5, TAIL / 4);
        }

        snprintf(label, sizeof(label), "acq/short_null_then_blk/r%d/blk", r);
        PARITY_SECTION(label) {
            fill_on(blk, big, 6, TAIL / 4);
        }

        ctx_sync();

        /* (2) the same with the NULL stream idle before the blocking one. */
        snprintf(label, sizeof(label), "acq/idle_null_then_blk/r%d/null", r);
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 5, TAIL / 4);
        }

        ctx_sync();
        snprintf(label, sizeof(label), "acq/idle_null_then_blk/r%d/blk", r);
        PARITY_SECTION(label) {
            fill_on(blk, big, 6, TAIL / 4);
        }

        ctx_sync();

        /* (3) a short NULL fill, 20 ms of host time, then the blocking stream. */
        snprintf(label, sizeof(label), "acq/sleep_null_then_blk/r%d/null", r);
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 5, TAIL / 4);
        }

        {
            double until = now_ms() + 20.0;

            while (now_ms() < until) {
            }
        }

        snprintf(label, sizeof(label), "acq/sleep_null_then_blk/r%d/blk", r);
        PARITY_SECTION(label) {
            fill_on(blk, big, 6, TAIL / 4);
        }

        ctx_sync();

        /* (4) a short NULL fill, then the non-blocking stream at once. */
        snprintf(label, sizeof(label), "acq/short_null_then_nb/r%d/null", r);
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 5, TAIL / 4);
        }

        snprintf(label, sizeof(label), "acq/short_null_then_nb/r%d/nb", r);
        PARITY_SECTION(label) {
            fill_on(nb, big, 6, TAIL / 4);
        }

        ctx_sync();

        /* (5) a long NULL fill, then two blocking submissions: is the second
         * one's acquire repeated? */
        snprintf(label, sizeof(label), "acq/long_null_then_blk_twice/r%d/null", r);
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 5, BIG / 4);
        }

        snprintf(label, sizeof(label), "acq/long_null_then_blk_twice/r%d/blk1", r);
        PARITY_SECTION(label) {
            fill_on(blk, big, 6, TAIL / 4);
        }

        snprintf(label, sizeof(label), "acq/long_null_then_blk_twice/r%d/blk2", r);
        PARITY_SECTION(label) {
            fill_on(blk, big, 7, TAIL / 4);
        }

        ctx_sync();

        /* (7) a long NULL fill, 20 ms of host time (the NULL work is done),
         * then the blocking stream: is the acquire still carried? */
        snprintf(label, sizeof(label), "acq/long_null_sleep_then_blk/r%d/null", r);
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 5, BIG / 4);
        }

        {
            double until = now_ms() + 20.0;

            while (now_ms() < until) {
            }
        }

        snprintf(label, sizeof(label), "acq/long_null_sleep_then_blk/r%d/blk", r);
        PARITY_SECTION(label) {
            fill_on(blk, big, 6, TAIL / 4);
        }

        ctx_sync();

        /* (8) a long NULL fill, then a non-blocking stream at once. */
        snprintf(label, sizeof(label), "acq/long_null_then_nb/r%d/null", r);
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 5, BIG / 4);
        }

        snprintf(label, sizeof(label), "acq/long_null_then_nb/r%d/nb", r);
        PARITY_SECTION(label) {
            fill_on(nb, big, 6, TAIL / 4);
        }

        ctx_sync();

        /* (6) a long NULL fill, then a blocking stream that has nothing else:
         * a second blocking stream (blk2) carries the same acquire? */
        snprintf(label, sizeof(label), "acq/long_null_then_blk2/r%d/null", r);
        PARITY_SECTION(label) {
            fill_on(nullptr, big, 5, BIG / 4);
        }

        snprintf(label, sizeof(label), "acq/long_null_then_blk2/r%d/blk2", r);
        PARITY_SECTION(label) {
            fill_on(blk2, big, 6, TAIL / 4);
        }

        ctx_sync();
    }

    destroy_stream(blk2);
    destroy_stream(nb);
    destroy_stream(blk);
    leave_ctx();
}

/* Does a stream keep the channel its first work took?  Its eighth stream lands
 * on the NULL stream's channel; its later work in phase_same went elsewhere.
 * Touch the eighth stream again, twice, and touch the first dummy again. */
static void phase_rebind(void) {
    mc_stream_t *dummy[7];
    mc_stream_t *s8;
    char label[64];

    enter_ctx();
    for (int i = 0; i < 7; i++) {
        dummy[i] = make_nonblocking();
        snprintf(label, sizeof(label), "rebind/dummy%d/first", i);
        touch(label, dummy[i]);
    }

    s8 = make_blocking();
    touch("rebind/s8/first", s8);
    touch("rebind/s8/again", s8);
    touch("rebind/s8/again2", s8);
    touch("rebind/dummy0/again", dummy[0]);
    touch("rebind/dummy6/again", dummy[6]);
    /* s8 after the NULL stream, idle, then pending. */
    PARITY_SECTION("rebind/null_small_idle") {
        fill_on(nullptr, big, 5, TAIL / 4);
    }

    ctx_sync();
    PARITY_SECTION("rebind/s8/after_null_idle") {
        fill_on(s8, (char *)big + BIG - TAIL, 6, TAIL / 4);
    }

    ctx_sync();
    PARITY_SECTION("rebind/null_big_pending") {
        fill_on(nullptr, big, 5, BIG / 4);
    }

    PARITY_SECTION("rebind/s8/after_null_pending") {
        fill_on(s8, (char *)big + BIG - TAIL, 7, TAIL / 4);
    }

    ctx_sync();
    PARITY_SECTION("rebind/dummy0/after_null_pending") {
        fill_on(dummy[0], (char *)big + BIG - TAIL, 8, TAIL / 4);
    }

    ctx_sync();

    destroy_stream(s8);
    for (int i = 0; i < 7; i++) {
        destroy_stream(dummy[i]);
    }

    leave_ctx();
}

int main(void) {
    phase_base();
    phase_creation_rev();
    phase_same("same_blk", true);
    phase_same("same_nb", false);
    phase_legacy();
    phase_acq();
    phase_rebind();
    return 0;
}
