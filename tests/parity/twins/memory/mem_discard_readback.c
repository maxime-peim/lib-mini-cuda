/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_discard_readback.c — libmc's twin of research's
 * memory/mem_discard_readback: the same sections and the same host reads,
 * made with libmc's nearest calls.
 *
 *   cuMemAllocManaged             ->  mc_malloc_managed
 *   cuMemPrefetchBatchAsync       ->  mc_mem_prefetch_batch
 *   cuMemDiscardBatchAsync        ->  mc_mem_discard_batch
 *   cuStreamSynchronize           ->  mc_stream_synchronize
 *   cuMemFree                     ->  mc_free
 */

#define _POSIX_C_SOURCE 200809L /* nanosleep */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define MIB(n) ((size_t)(n) << 20)

static const size_t offsets[] = {0, 1, 2, 3, 4, 5, 6, 7, 4096, 65536, MIB(1), MIB(2) - 1};

static mc_ctx_t *ctx;
static mc_stream_t *stream;

static void readback(const char *label, void *a) {
    char line[256];
    size_t at = 0;

    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        at += (size_t)snprintf(line + at, sizeof(line) - at, "%s%02x", i == 0 ? "" : " ",
                               ((volatile unsigned char *)a)[offsets[i]]);
    }

    PARITY_RESULT(label, "%s", line);
}

static void touch(void *p, size_t n, char v) {
    for (size_t i = 0; i < n; i += 4096) {
        ((volatile char *)p)[i] = v;
    }
}

/* Touch the range with 0x01, then discard it and synchronize. */
static void history(void *a) {
    const void *p[] = {a};
    size_t n[] = {MIB(2)};

    touch(a, MIB(2), 1);
    PARITY_SECTION("cuMemDiscardBatchAsync/history") {
        PARITY_CHECK(mc_mem_discard_batch(ctx, p, n, 1, 0, stream) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/history") {
        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    }
}

/* Fill, prefetch to the GPU, optionally discard, synchronize, optionally wait,
 * then read. */
static void run(const char *how, void *a, int discard, int wait_ms) {
    static const mc_mem_location_t gpu = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};
    const void *p[] = {a};
    size_t n[] = {MIB(2)};
    size_t starts[1];
    starts[0] = 0;
    char label[96];

    memset(a, 0x5a, MIB(2));
    snprintf(label, sizeof(label), "cuMemPrefetchBatchAsync/%s", how);
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_mem_prefetch_batch(ctx, p, n, 1, &gpu, starts, 1, 0, stream) == MC_OK);
    }

    if (discard) {
        snprintf(label, sizeof(label), "cuMemDiscardBatchAsync/%s", how);
        PARITY_SECTION(label) {
            PARITY_CHECK(mc_mem_discard_batch(ctx, p, n, 1, 0, stream) == MC_OK);
        }
    }

    snprintf(label, sizeof(label), "cuStreamSynchronize/%s", how);
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    }

    if (wait_ms != 0) {
        struct timespec t = {.tv_nsec = (long)wait_ms * 1000000L};

        nanosleep(&t, nullptr);
    }

    snprintf(label, sizeof(label), "readback/%s", how);
    readback(label, a);
}

int main(void) {
    void *a;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &stream) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(ctx, MIB(2), &a) == MC_OK);

    run("no-discard", a, 0, 0);
    run("discard", a, 1, 0);
    run("discard/wait", a, 1, 10);
    run("no-discard/again", a, 0, 0);
    history(a);
    run("after-discard/no-discard", a, 0, 0);
    history(a);
    run("after-discard/discard", a, 1, 0);

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
