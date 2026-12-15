/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_stream_demo.c — streams and events on a GPU.
 *
 *   1. Cross-stream wait: stream A uploads a buffer, stream B waits for
 *      A's event on the GPU and downloads it.  The device buffer starts
 *      with other contents, so a wait that did not hold reads them back.
 *   2. Deep queue: more small copies on one stream than the channel ring
 *      holds, so submission wraps the ring and waits for space.
 *   3. Overlap: an H2D on one stream and a D2H on another, timed against
 *      the same two copies one after the other on a single stream.  The
 *      speedup is reported, not asserted: it depends on the copy engines
 *      and the PCIe link.
 *
 *     sudo ./build/bin/mc_stream_demo [--size 64M] [--device N]
 *
 * Exit codes: 0 = PASS, 1 = verify failure, 2 = CLI error, 3 = setup failure.
 */
#include "mc_test_helpers.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define DEFAULT_SIZE (64ULL * 1024ULL * 1024ULL)
#define SMALL_COPIES 1000
#define SMALL_BYTES 4096

#define CHECK(call)                                                                                \
    do {                                                                                           \
        mc_status_t _e = (call);                                                                   \
        if (_e != MC_OK) {                                                                         \
            fprintf(stderr, "FAIL: %s returned %d at line %d\n", #call, (int)_e, __LINE__);        \
            rc = 1;                                                                                \
            goto out;                                                                              \
        }                                                                                          \
    } while (0)

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

int main(int argc, char **argv) {
    mc_test_args_t args = {.n_bytes = DEFAULT_SIZE, .iters = 1};
    mc_init_params_t params = {.size = sizeof(mc_init_params_t)};
    mc_ctx_t *ctx = nullptr;
    mc_stream_t *a = nullptr;
    mc_stream_t *b = nullptr;
    mc_event_t *ev = nullptr;
    uint32_t *up = nullptr;
    uint32_t *down = nullptr;
    uint32_t *dev = nullptr;
    uint32_t *dev2 = nullptr;
    size_t n;
    size_t nw;
    size_t bad;
    double t;
    double serial;
    double overlap;
    int rc = 0;
    int i;

    switch (mc_test_parse_args(argc, argv, &args)) {
    case MC_TEST_ARGS_OK:
        break;
    case MC_TEST_ARGS_HELP:
        return 0;
    case MC_TEST_ARGS_ERROR:
        return 2;
    }

    n = args.n_bytes;
    nw = n / sizeof(uint32_t);
    if (n < (size_t)SMALL_COPIES * SMALL_BYTES) {
        fprintf(stderr, "--size must be at least %d bytes\n", SMALL_COPIES * SMALL_BYTES);
        return 2;
    }

    params.device = args.device;
    if (mc_init_ex(&ctx, &params) != MC_OK) {
        fprintf(stderr, "mc_init_ex failed\n");
        return 3;
    }

    CHECK(mc_malloc_host(ctx, n, (void **)&up));
    CHECK(mc_malloc_host(ctx, n, (void **)&down));
    CHECK(mc_malloc_device(ctx, n, (void **)&dev));
    CHECK(mc_malloc_device(ctx, n, (void **)&dev2));
    if (!up || !down || !dev || !dev2 || mc_stream_create(ctx, &a) != MC_OK ||
        mc_stream_create(ctx, &b) != MC_OK || mc_event_create(ctx, &ev, 0) != MC_OK) {
        fprintf(stderr, "setup failed\n");
        rc = 3;
        goto out;
    }

    /* 1. Cross-stream wait. */
    mc_test_seed_pattern(down, nw, 0x0BADF00Du);
    CHECK(mc_memcpy(ctx, dev, down, n));
    mc_test_seed_pattern(up, nw, 0x5EEDF00Du);
    memset(down, 0, n);
    for (i = 0; i < 4; i++) {
        CHECK(mc_memcpy_async(ctx, dev, up, n, a));
    }

    CHECK(mc_event_record(ctx, ev, a));
    CHECK(mc_stream_wait_event(ctx, b, ev));
    CHECK(mc_memcpy_async(ctx, down, dev, n, b));
    printf("cross-stream: A %s, B %s right after queueing\n",
           mc_stream_query(ctx, a) == MC_OK ? "done" : "busy",
           mc_stream_query(ctx, b) == MC_OK ? "done" : "busy");
    CHECK(mc_stream_synchronize(ctx, b));
    if (mc_event_query(ctx, ev) != MC_OK) {
        printf("FAIL: B finished before the event it waited on\n");
        rc = 1;
        goto out;
    }

    if (!mc_test_verify_pattern(down, nw, 0x5EEDF00Du, &bad)) {
        printf("FAIL: cross-stream readback wrong at dword %zu: 0x%08x\n", bad, down[bad]);
        rc = 1;
        goto out;
    }

    printf("cross-stream wait: %zu bytes ok\n", n);

    /* 2. Deep queue: each copy moves its own 4 KiB slice. */
    for (i = 0; i < SMALL_COPIES; i++) {
        mc_test_seed_pattern(up + (size_t)i * SMALL_BYTES / 4, SMALL_BYTES / 4, 0xA0000000u + i);
    }

    memset(down, 0, n);
    for (i = 0; i < SMALL_COPIES; i++) {
        size_t off = (size_t)i * SMALL_BYTES;
        CHECK(mc_memcpy_async(ctx, (char *)dev2 + off, (char *)up + off, SMALL_BYTES, nullptr));
    }

    CHECK(mc_memcpy_async(ctx, down, dev2, (size_t)SMALL_COPIES * SMALL_BYTES, nullptr));
    CHECK(mc_stream_synchronize(ctx, nullptr));
    for (i = 0; i < SMALL_COPIES; i++) {
        if (!mc_test_verify_pattern(down + (size_t)i * SMALL_BYTES / 4, SMALL_BYTES / 4,
                                    0xA0000000u + i, &bad)) {
            printf("FAIL: deep queue slice %d wrong at dword %zu\n", i, bad);
            rc = 1;
            goto out;
        }
    }

    printf("deep queue: %d copies ok\n", SMALL_COPIES);

    /* 3. Overlap.  Warm both directions first. */
    CHECK(mc_memcpy(ctx, dev, up, n));
    CHECK(mc_memcpy(ctx, down, dev2, n));

    t = now_s();
    CHECK(mc_memcpy_async(ctx, dev, up, n, a));
    CHECK(mc_memcpy_async(ctx, down, dev2, n, a));
    CHECK(mc_stream_synchronize(ctx, a));
    serial = now_s() - t;

    t = now_s();
    CHECK(mc_memcpy_async(ctx, dev, up, n, a));
    CHECK(mc_memcpy_async(ctx, down, dev2, n, b));
    CHECK(mc_stream_synchronize(ctx, a));
    CHECK(mc_stream_synchronize(ctx, b));
    overlap = now_s() - t;

    printf("overlap: H2D+D2H of %zu MiB each: one stream %.2f ms, two streams %.2f ms "
           "(%.2fx)\n",
           n >> 20, serial * 1e3, overlap * 1e3, serial / overlap);

    printf("PASS\n");

out:
    MC_TEST_MUST(mc_event_destroy(ctx, ev));
    MC_TEST_MUST(mc_stream_destroy(ctx, b));
    MC_TEST_MUST(mc_stream_destroy(ctx, a));
    MC_TEST_MUST(mc_free(ctx, dev2));
    MC_TEST_MUST(mc_free(ctx, dev));
    MC_TEST_MUST(mc_free(ctx, down));
    MC_TEST_MUST(mc_free(ctx, up));
    MC_TEST_MUST(mc_fini(ctx));
    return rc;
}
