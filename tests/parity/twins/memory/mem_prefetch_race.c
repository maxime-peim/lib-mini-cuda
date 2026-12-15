/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_prefetch_race.c — libmc's twin of mem_prefetch_race.c: the same
 * rounds, made with libmc's nearest calls.  A prefetch still migrating keeps
 * the next one on the stream waiting for its release, so the stream's cell
 * never has two in flight.
 *
 *   cuMemPrefetchAsync      ->  mc_mem_prefetch
 *   cuStreamQuery           ->  mc_stream_query
 *   cuStreamSynchronize     ->  mc_stream_synchronize
 */

#define _POSIX_C_SOURCE 200809L

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define MIB(n) ((size_t)(n) << 20)
#define ROUNDS 200
#define DEADLINE_US 5000000.0

static mc_ctx_t *ctx;

static double now_us(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static mc_status_t prefetch(void *p, size_t n, mc_mem_location_type_t type, mc_stream_t *s) {
    mc_mem_location_t loc = {.type = type, .id = 0};

    return mc_mem_prefetch(ctx, p, n, loc, s);
}

/* Poll the stream until idle or the deadline: the time it took, or -1. */
static double idle_after(mc_stream_t *s) {
    double t0 = now_us();
    mc_status_t rc = mc_stream_query(ctx, s);

    while (rc == MC_ENOTREADY) {
        if (now_us() - t0 > DEADLINE_US) {
            return -1;
        }

        rc = mc_stream_query(ctx, s);
    }

    return rc == MC_OK ? now_us() - t0 : -2;
}

int main(void) {
    mc_stream_t *s;
    void *big;
    void *tiny;
    mc_status_t rc[2] = {};
    int idle = 0;
    int stuck = 0;
    int freed = 0;
    int failed = 0;
    double longest = 0;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(ctx, MIB(64), &big) == MC_OK && big != nullptr);
    PARITY_CHECK(mc_malloc_managed(ctx, 4096, &tiny) == MC_OK && tiny != nullptr);
    PARITY_CHECK(prefetch(tiny, 4096, MC_MEM_LOCATION_TYPE_DEVICE, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    for (int i = 0; i < ROUNDS; i++) {
        double waited;

        for (size_t off = 0; off < MIB(64); off += 4096) {
            ((volatile char *)big)[off] = (char)i; /* back on the CPU */
        }

        if (i == 0) {
            PARITY_SECTION("cuMemPrefetchAsync/race/first") {
                rc[0] = prefetch(big, MIB(64), MC_MEM_LOCATION_TYPE_DEVICE, s);
                rc[1] = prefetch(tiny, 4096, MC_MEM_LOCATION_TYPE_DEVICE, s);
            }
        } else {
            rc[0] = prefetch(big, MIB(64), MC_MEM_LOCATION_TYPE_DEVICE, s);
            rc[1] = prefetch(tiny, 4096, MC_MEM_LOCATION_TYPE_DEVICE, s);
        }

        if (rc[0] != MC_OK || rc[1] != MC_OK) {
            failed++;
            continue;
        }

        waited = idle_after(s);
        if (waited >= 0) {
            idle++;
            longest = waited > longest ? waited : longest;
            continue;
        }

        stuck++;
        printf("round %d: not idle after %.0f us (%.0f)\n", i, DEADLINE_US, waited);
        if (prefetch(tiny, 4096, MC_MEM_LOCATION_TYPE_DEVICE, s) == MC_OK && idle_after(s) >= 0) {
            freed++;
        }
    }

    PARITY_RESULT("cuMemPrefetchAsync/race/first", "%s %s", parity_mc_status(rc[0]),
                  parity_mc_status(rc[1]));
    PARITY_RESULT("cuMemPrefetchAsync/race/rounds",
                  "%d idle, %d stuck (%d freed by a prefetch), %d failed", idle, stuck, freed,
                  failed);
    printf("longest wait to idle: %.0f us\n", longest);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
