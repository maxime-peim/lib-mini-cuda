/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_prefetch_cell.c — libmc's twin of mem_prefetch_cell.c: what lands in
 * a stream's semaphore cell when UVM refuses a prefetch's migration, read
 * through the tracer's record of each UVM_MIGRATE (migrate_hook.h).
 *
 *   cuMemPrefetchAsync   ->  mc_mem_prefetch
 *   cuStreamQuery        ->  mc_stream_query
 *   cuStreamSynchronize  ->  mc_stream_synchronize
 */
#define _GNU_SOURCE /* gettid: who made a UVM_MIGRATE */

#define _POSIX_C_SOURCE 200809L

#include "migrate_hook.h"
#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define MIB(n) ((size_t)(n) << 20)
#define UNKNOWN ((void *)(uintptr_t)0x1000)
#define DEADLINE_US 5000000.0

static mc_ctx_t *ctx;

static double now_us(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static mc_status_t prefetch(void *p, size_t n, mc_stream_t *s) {
    mc_mem_location_t loc = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};

    return mc_mem_prefetch(ctx, p, n, loc, s);
}

/* Poll the stream until idle or the deadline. */
static mc_status_t idle(mc_stream_t *s) {
    double t0 = now_us();
    mc_status_t rc = mc_stream_query(ctx, s);

    while (rc == MC_ENOTREADY && now_us() - t0 < DEADLINE_US) {
        rc = mc_stream_query(ctx, s);
    }

    return rc;
}

/* The UVM_MIGRATE calls since `before`: how many, and the last one's status,
 * maker, payload and cell. */
static const char *calls_since(int before, char *buf, size_t len) {
    char cell[24];
    int n = migrate_count();
    migrate_call_t c;

    if (n == before) {
        snprintf(buf, len, "no UVM_MIGRATE");
        return buf;
    }

    c = migrate_call(n - 1);
    snprintf(buf, len, "%d UVM_MIGRATE, last status 0x%x by %s, payload +%d, cell %s", n - before,
             c.status, migrate_by(c), (int)(c.payload - migrate_call(before - 1).payload),
             migrate_cell_vs_payload(c, cell, sizeof(cell)));
    return buf;
}

int main(void) {
    mc_stream_t *s;
    void *big;
    void *tiny;
    mc_status_t rc;
    mc_status_t q;
    char at_return[128];
    char at_idle[128];
    int before;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(ctx, MIB(64), &big) == MC_OK && big != nullptr);
    PARITY_CHECK(mc_malloc_managed(ctx, 4096, &tiny) == MC_OK && tiny != nullptr);
    PARITY_CHECK(prefetch(tiny, 4096, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_CHECK(migrate_count() == 1);

    before = migrate_count();
    PARITY_SECTION("cuMemPrefetchAsync/refused/idle") {
        rc = prefetch(UNKNOWN, 4096, s);
    }

    calls_since(before, at_return, sizeof(at_return));
    q = idle(s);
    calls_since(before, at_idle, sizeof(at_idle));
    PARITY_RESULT("cuMemPrefetchAsync/refused/idle", "%s; at return: %s; query %s; once idle: %s",
                  parity_mc_status(rc), at_return, parity_mc_status(q), at_idle);

    for (size_t off = 0; off < MIB(64); off += 4096) {
        ((volatile char *)big)[off] = 1; /* on the CPU, so the migration has work */
    }

    before = migrate_count();
    PARITY_SECTION("cuMemPrefetchAsync/refused/behind-prefetch") {
        PARITY_CHECK(prefetch(big, MIB(64), s) == MC_OK);
        rc = prefetch(UNKNOWN, 4096, s);
    }

    calls_since(before, at_return, sizeof(at_return));
    q = idle(s);
    calls_since(before, at_idle, sizeof(at_idle));
    PARITY_RESULT("cuMemPrefetchAsync/refused/behind-prefetch",
                  "%s; at return: %s; query %s; once idle: %s", parity_mc_status(rc), at_return,
                  parity_mc_status(q), at_idle);

    before = migrate_count();
    PARITY_SECTION("cuMemPrefetchAsync/refused/next") {
        rc = prefetch(tiny, 4096, s);
    }

    q = idle(s);
    calls_since(before, at_idle, sizeof(at_idle));
    PARITY_RESULT("cuMemPrefetchAsync/refused/next", "%s; query %s; once idle: %s",
                  parity_mc_status(rc), parity_mc_status(q), at_idle);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
