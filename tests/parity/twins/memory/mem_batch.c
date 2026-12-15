/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_batch.mc.c — libmc's twin of mem_batch.c: the same sections, made with
 * libmc's nearest calls.
 *
 *   cuMemPrefetchBatchAsync            ->  mc_mem_prefetch_batch
 *   cuMemDiscardBatchAsync             ->  mc_mem_discard_batch
 *   cuMemDiscardAndPrefetchBatchAsync  ->  mc_mem_discard_and_prefetch_batch
 *   cuMemPrefetchAsync                 ->  mc_mem_prefetch
 *   cuEventRecord / cuEventSynchronize ->  mc_event_record / mc_event_synchronize
 *
 * The NULL, legacy and per-thread sections pass their handles: libmc's legacy
 * stream is the NULL stream, and its per-thread stream is the calling thread's.
 */

#define _POSIX_C_SOURCE 200809L

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define MIB(n) ((size_t)(n) << 20)

#define BUSY MIB(512)
#define LARGE MIB(256)

static mc_ctx_t *ctx;
static mc_mem_location_t gpu = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};
static mc_mem_location_t host = {.type = MC_MEM_LOCATION_TYPE_HOST, .id = 0};
static void *big[2];

static double now_us(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static void touch(void *p, size_t n, char v) {
    for (size_t i = 0; i < n; i += 4096) {
        ((volatile char *)p)[i] = v;
    }
}

static void busy(mc_stream_t *s) {
    PARITY_CHECK(mc_memcpy_async(ctx, big[1], big[0], BUSY, s) == MC_OK);
}

static void prefetch_batch(const char *label, const void **p, size_t *n, size_t count,
                           mc_mem_location_t *locs, size_t *idx, size_t nlocs,
                           unsigned long long flags, mc_stream_t *s) {
    mc_status_t rc;
    double t0 = now_us();

    PARITY_SECTION(label) {
        rc = mc_mem_prefetch_batch(ctx, p, n, count, locs, idx, nlocs, flags, s);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    printf("%s -> %.0f us\n", label, now_us() - t0);
}

static void discard_batch(const char *label, const void **p, size_t *n, size_t count,
                          unsigned long long flags, mc_stream_t *s) {
    mc_status_t rc;
    double t0 = now_us();

    PARITY_SECTION(label) {
        rc = mc_mem_discard_batch(ctx, p, n, count, flags, s);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    printf("%s -> %.0f us\n", label, now_us() - t0);
}

static void both_batch(const char *label, const void **p, size_t *n, size_t count,
                       mc_mem_location_t *locs, size_t *idx, size_t nlocs, mc_stream_t *s) {
    mc_status_t rc;
    double t0 = now_us();

    PARITY_SECTION(label) {
        rc = mc_mem_discard_and_prefetch_batch(ctx, p, n, count, locs, idx, nlocs, 0, s);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    printf("%s -> %.0f us\n", label, now_us() - t0);
}

static void sync(const char *label, mc_stream_t *s) {
    double t0 = now_us();

    PARITY_SECTION(label) {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    printf("%s -> %.0f us\n", label, now_us() - t0);
}

int main(void) {
    mc_stream_t *s;
    mc_stream_t *s2;
    mc_event_t *ev;
    void *a;
    void *b;
    void *large[2];
    void *device;
    mc_status_t rc;
    double t0;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &s) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &s2) == MC_OK);
    PARITY_CHECK(mc_event_create(ctx, &ev, 0) == MC_OK);
    rc = mc_malloc_managed(ctx, MIB(8), &a);
    PARITY_CHECK(rc == MC_OK && a != nullptr);
    rc = mc_malloc_managed(ctx, MIB(8), &b);
    PARITY_CHECK(rc == MC_OK && b != nullptr);
    rc = mc_malloc_managed(ctx, LARGE, &large[0]);
    PARITY_CHECK(rc == MC_OK && large[0] != nullptr);
    rc = mc_malloc_managed(ctx, LARGE, &large[1]);
    PARITY_CHECK(rc == MC_OK && large[1] != nullptr);
    rc = mc_malloc_device(ctx, BUSY, &big[0]);
    PARITY_CHECK(rc == MC_OK && big[0] != nullptr);
    rc = mc_malloc_device(ctx, BUSY, &big[1]);
    PARITY_CHECK(rc == MC_OK && big[1] != nullptr);
    rc = mc_malloc_device(ctx, MIB(2), &device);
    PARITY_CHECK(rc == MC_OK && device != nullptr);
    touch(a, MIB(8), 1);
    touch(b, MIB(8), 1);
    printf("a %p b %p\n", (void *)a, (void *)b);

    {
        const void *p[] = {b, (char *)a + MIB(1), a, (char *)a + MIB(4) + 100};
        size_t n[] = {MIB(1), MIB(1), MIB(1), 1000};
        size_t idx[] = {0, 2};
        mc_mem_location_t locs[] = {gpu, host};

        prefetch_batch("cuMemPrefetchBatchAsync/idle/four", p, n, 4, locs, idx, 2, 0, s);
        sync("cuStreamSynchronize/after-batch", s);
        prefetch_batch("cuMemPrefetchBatchAsync/idle/one-loc", p, n, 4, locs, idx, 1, 0, s);
        sync("cuStreamSynchronize/after-one-loc", s);
    }

    {
        const void *p[] = {a, b};
        size_t n[] = {MIB(8), MIB(8)};
        size_t idx[1] = {};

        PARITY_SECTION("cuMemcpyDtoDAsync/busy") {
            busy(s);
        }

        prefetch_batch("cuMemPrefetchBatchAsync/busy/host", p, n, 2, &host, idx, 1, 0, s);
        sync("cuStreamSynchronize/busy-prefetch", s);
    }

    {
        const void *p[] = {a, (char *)b + MIB(1)};
        size_t n[] = {MIB(2), MIB(1)};

        discard_batch("cuMemDiscardBatchAsync/idle/two", p, n, 2, 0, s);
        PARITY_SECTION("cuMemcpyDtoDAsync/busy-discard") {
            busy(s);
        }

        discard_batch("cuMemDiscardBatchAsync/busy/two", p, n, 2, 0, s);
        rc = mc_stream_query(ctx, s);
        PARITY_RESULT("cuStreamQuery/after-busy-discard", "%s", parity_mc_status(rc));
        sync("cuStreamSynchronize/busy-discard", s);
    }

    {
        const void *p[] = {a};
        size_t n[] = {MIB(2)};
        size_t idx[1] = {};

        memset(a, 0x5a, MIB(2));
        prefetch_batch("cuMemPrefetchBatchAsync/readback/gpu", p, n, 1, &gpu, idx, 1, 0, s);
        discard_batch("cuMemDiscardBatchAsync/readback", p, n, 1, 0, s);
        sync("cuStreamSynchronize/readback", s);
        PARITY_RESULT("cuMemDiscardBatchAsync/readback/after-discard", "0x%02x 0x%02x",
                      ((volatile unsigned char *)a)[0], ((volatile unsigned char *)a)[MIB(1)]);
        ((volatile unsigned char *)a)[0] = 0x33;
        PARITY_RESULT("cuMemDiscardBatchAsync/readback/after-write", "0x%02x",
                      ((volatile unsigned char *)a)[0]);
    }

    {
        const void *p[] = {a, b, (char *)a + MIB(4)};
        size_t n[] = {MIB(2), MIB(2), MIB(2)};
        size_t idx[] = {0, 1};
        mc_mem_location_t locs[] = {gpu, host};

        both_batch("cuMemDiscardAndPrefetchBatchAsync/idle/three", p, n, 3, locs, idx, 2, s);
        sync("cuStreamSynchronize/after-both", s);
        PARITY_SECTION("cuMemcpyDtoDAsync/busy-both") {
            busy(s);
        }

        both_batch("cuMemDiscardAndPrefetchBatchAsync/busy/three", p, n, 3, locs, idx, 2, s);
        sync("cuStreamSynchronize/busy-both", s);
    }

    {
        const void *p[] = {a, b};
        size_t n[] = {MIB(1), MIB(1)};
        size_t idx0[1] = {};
        size_t idx1[] = {1};
        size_t idx00[] = {0, 0};
        size_t idx02[] = {0, 2};
        mc_mem_location_t locs[] = {gpu, host};
        mc_mem_location_t dev7 = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 7};
        const void *mid[] = {a, device, b};
        size_t midn[] = {MIB(1), MIB(1), MIB(1)};
        const void *odd[] = {(char *)a + 100};
        size_t oddn[] = {1000};
        const void *past[] = {(char *)a + MIB(8) - 4096};
        size_t pastn[] = {8192};
        const void *unknown[] = {(const void *)0x1000};
        size_t unknownn[] = {4096};

        prefetch_batch("cuMemPrefetchBatchAsync/flags", p, n, 2, locs, idx0, 1, 1, s);
        prefetch_batch("cuMemPrefetchBatchAsync/count-0", p, n, 0, locs, idx0, 1, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/nlocs-0", p, n, 2, locs, idx0, 0, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/idx-first-1", p, n, 2, locs, idx1, 1, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/idx-repeat", p, n, 2, locs, idx00, 2, 0, s);
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
        prefetch_batch("cuMemPrefetchBatchAsync/idx-past-count", p, n, 2, locs, idx02, 2, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/nlocs-past-count", p, n, 1, locs, idx0, 2, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/device-7", p, n, 2, &dev7, idx0, 1, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/null-stream", p, n, 2, locs, idx0, 1, 0, nullptr);
        prefetch_batch("cuMemPrefetchBatchAsync/legacy-stream", p, n, 2, locs, idx0, 1, 0,
                       MC_STREAM_LEGACY);
        prefetch_batch("cuMemPrefetchBatchAsync/per-thread-stream", p, n, 2, locs, idx0, 1, 0,
                       MC_STREAM_PER_THREAD);
        prefetch_batch("cuMemPrefetchBatchAsync/bad-middle", mid, midn, 3, locs, idx0, 1, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/unaligned", odd, oddn, 1, locs, idx0, 1, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/past-end", past, pastn, 1, locs, idx0, 1, 0, s);
        prefetch_batch("cuMemPrefetchBatchAsync/unknown", unknown, unknownn, 1, locs, idx0, 1, 0,
                       s);
        discard_batch("cuMemDiscardBatchAsync/flags", p, n, 2, 1, s);
        discard_batch("cuMemDiscardBatchAsync/count-0", p, n, 0, 0, s);
        discard_batch("cuMemDiscardBatchAsync/null-stream", p, n, 2, 0, nullptr);
        discard_batch("cuMemDiscardBatchAsync/legacy-stream", p, n, 2, 0, MC_STREAM_LEGACY);
        discard_batch("cuMemDiscardBatchAsync/bad-middle", mid, midn, 3, 0, s);
        discard_batch("cuMemDiscardBatchAsync/unaligned", odd, oddn, 1, 0, s);
        discard_batch("cuMemDiscardBatchAsync/past-end", past, pastn, 1, 0, s);
        discard_batch("cuMemDiscardBatchAsync/unknown", unknown, unknownn, 1, 0, s);
        both_batch("cuMemDiscardAndPrefetchBatchAsync/nlocs-0", p, n, 2, locs, idx0, 0, s);
        both_batch("cuMemDiscardAndPrefetchBatchAsync/legacy-stream", p, n, 2, locs, idx0, 1,
                   MC_STREAM_LEGACY);
        both_batch("cuMemDiscardAndPrefetchBatchAsync/bad-middle", mid, midn, 3, locs, idx0, 1, s);
        PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, s2) == MC_OK);
    }

    touch(large[0], LARGE, 1);
    touch(large[1], LARGE, 1);
    {
        PARITY_SECTION("cuMemPrefetchAsync/event/large") {
            PARITY_CHECK(mc_mem_prefetch(ctx, large[0], LARGE, gpu, s) == MC_OK);
        }

        PARITY_SECTION("cuEventRecord/after-prefetch") {
            PARITY_CHECK(mc_event_record(ctx, ev, s) == MC_OK);
        }

        rc = mc_event_query(ctx, ev);
        PARITY_RESULT("cuEventQuery/after-prefetch", "%s", parity_mc_status(rc));
        t0 = now_us();
        PARITY_SECTION("cuEventSynchronize/after-prefetch") {
            PARITY_CHECK(mc_event_synchronize(ctx, ev) == MC_OK);
        }

        printf("cuEventSynchronize/after-prefetch -> %.0f us\n", now_us() - t0);
        sync("cuStreamSynchronize/after-event", s);
    }

    t0 = now_us();
    PARITY_SECTION("cuMemPrefetchAsync/two-busy-streams") {
        busy(s);
        PARITY_CHECK(mc_memcpy_async(ctx, (char *)big[1] + MIB(256), big[0], MIB(256), s2) ==
                     MC_OK);
        PARITY_CHECK(mc_mem_prefetch(ctx, large[0], LARGE, host, s) == MC_OK);
        PARITY_CHECK(mc_mem_prefetch(ctx, large[1], MIB(8), host, s2) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, s2) == MC_OK);
        printf("s2 synchronized -> %.0f us\n", now_us() - t0);
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
        printf("s synchronized -> %.0f us\n", now_us() - t0);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    PARITY_CHECK(mc_free(ctx, b) == MC_OK);
    PARITY_CHECK(mc_free(ctx, large[0]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, large[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, device) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big[0]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big[1]) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, ev) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s2) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
