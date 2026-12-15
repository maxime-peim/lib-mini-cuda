/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_prefetch.mc.c — libmc's twin of mem_prefetch.c: the same sections, made
 * with libmc's nearest calls.
 *
 *   cuMemPrefetchAsync      ->  mc_mem_prefetch
 *   cuMemcpyDtoDAsync       ->  mc_memcpy_async
 *   cuStreamSynchronize     ->  mc_stream_synchronize
 *   cuStreamQuery           ->  mc_stream_query
 *   cuCtxSynchronize        ->  mc_stream_synchronize on each stream
 */

#define _POSIX_C_SOURCE 200809L

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define MIB(n) ((size_t)(n) << 20)

#define BUSY MIB(512)

static mc_ctx_t *ctx;

static double now_us(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static void show(const char *label, void *p, size_t n) {
    int type = 0x5a5a5a5a;
    int id = 0x5a5a5a5a;
    int loc = 0x5a5a5a5a;
    mc_status_t rc[3];

    rc[0] = mc_mem_range_get_attribute(ctx, &loc, sizeof(loc),
                                       MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION, p, n);
    rc[1] = mc_mem_range_get_attribute(ctx, &type, sizeof(type),
                                       MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE, p, n);
    rc[2] = mc_mem_range_get_attribute(ctx, &id, sizeof(id),
                                       MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_ID, p, n);
    PARITY_RESULT(label, "last-prefetch %s %d; type %s %d; id %s %d", parity_mc_status(rc[0]), loc,
                  parity_mc_status(rc[1]), type, parity_mc_status(rc[2]), id);
}

static void prefetch(const char *label, void *p, size_t n, mc_mem_location_type_t type, int id,
                     mc_stream_t *s) {
    mc_mem_location_t loc = {.type = type, .id = id};
    mc_status_t rc;
    double t0 = now_us();

    PARITY_SECTION(label) {
        rc = mc_mem_prefetch(ctx, p, n, loc, s);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    printf("%s -> %.0f us\n", label, now_us() - t0);
}

int main(void) {
    mc_stream_t *s;
    mc_stream_t *s2;
    void *m;
    void *piece;
    void *big[2];
    void *device;
    mc_status_t rc;
    double t0;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s2) == MC_OK);
    rc = mc_malloc_managed(ctx, MIB(8), &m);
    PARITY_CHECK(rc == MC_OK && m != nullptr);
    rc = mc_malloc_managed(ctx, 1000, &piece);
    PARITY_CHECK(rc == MC_OK && piece != nullptr);
    rc = mc_malloc_device(ctx, BUSY, &big[0]);
    PARITY_CHECK(rc == MC_OK && big[0] != nullptr);
    rc = mc_malloc_device(ctx, BUSY, &big[1]);
    PARITY_CHECK(rc == MC_OK && big[1] != nullptr);
    rc = mc_malloc_device(ctx, MIB(2), &device);
    PARITY_CHECK(rc == MC_OK && device != nullptr);
    for (size_t i = 0; i < MIB(8); i += 4096) {
        ((volatile char *)m)[i] = 1;
    }

    printf("m %p piece %p\n", (void *)m, (void *)piece);
    show("cuMemPrefetchAsync/readback/fresh", m, MIB(8));

    prefetch("cuMemPrefetchAsync/idle/gpu", m, MIB(8), MC_MEM_LOCATION_TYPE_DEVICE, 0, s);
    show("cuMemPrefetchAsync/readback/after-gpu", m, MIB(8));
    PARITY_SECTION("cuMemcpyDtoDAsync/after-prefetch") {
        PARITY_CHECK(mc_memcpy_async(ctx, device, m, MIB(2), s) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/after-prefetch") {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    PARITY_SECTION("cuMemcpyDtoDAsync/busy") {
        PARITY_CHECK(mc_memcpy_async(ctx, big[1], big[0], BUSY, s) == MC_OK);
    }

    prefetch("cuMemPrefetchAsync/busy/host", m, MIB(8), MC_MEM_LOCATION_TYPE_HOST, 0, s);
    rc = mc_stream_query(ctx, s);
    PARITY_RESULT("cuStreamQuery/after-busy-prefetch", "%s", parity_mc_status(rc));
    t0 = now_us();
    PARITY_SECTION("cuStreamSynchronize/busy") {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    printf("cuStreamSynchronize/busy -> %.0f us\n", now_us() - t0);
    show("cuMemPrefetchAsync/readback/after-host", m, MIB(8));

    t0 = now_us();
    PARITY_CHECK(mc_memcpy_async(ctx, big[1], big[0], BUSY, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    printf("busy copy alone -> %.0f us\n", now_us() - t0);

    prefetch("cuMemPrefetchAsync/second-stream/gpu", m, MIB(8), MC_MEM_LOCATION_TYPE_DEVICE, 0, s2);
    prefetch("cuMemPrefetchAsync/null-stream/host", m, MIB(8), MC_MEM_LOCATION_TYPE_HOST, 0,
             nullptr);
    prefetch("cuMemPrefetchAsync/repeat/host", m, MIB(8), MC_MEM_LOCATION_TYPE_HOST, 0, s);
    PARITY_SECTION("cuMemcpyDtoDAsync/second-stream/after-prefetch") {
        PARITY_CHECK(mc_memcpy_async(ctx, device, m, MIB(2), s2) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s2) == MC_OK);

    prefetch("cuMemPrefetchAsync/piece/gpu", piece, 1000, MC_MEM_LOCATION_TYPE_DEVICE, 0, s);
    prefetch("cuMemPrefetchAsync/piece+100/gpu", (char *)piece + 100, 10,
             MC_MEM_LOCATION_TYPE_DEVICE, 0, s);
    prefetch("cuMemPrefetchAsync/first-half/gpu", m, MIB(4), MC_MEM_LOCATION_TYPE_DEVICE, 0, s);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    show("cuMemPrefetchAsync/readback/first-half", m, MIB(4));
    show("cuMemPrefetchAsync/readback/second-half", (char *)m + MIB(4), MIB(4));
    show("cuMemPrefetchAsync/readback/all-of-m", m, MIB(8));
    prefetch("cuMemPrefetchAsync/host-numa-0", m, MIB(8), MC_MEM_LOCATION_TYPE_HOST_NUMA, 0, s);
    prefetch("cuMemPrefetchAsync/host-numa-current", m, MIB(8),
             MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT, 0, s);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    show("cuMemPrefetchAsync/readback/after-host-numa", m, MIB(8));

    prefetch("cuMemPrefetchAsync/device-7", m, MIB(8), MC_MEM_LOCATION_TYPE_DEVICE, 7, s);
    prefetch("cuMemPrefetchAsync/none", m, MIB(8), MC_MEM_LOCATION_TYPE_INVALID, 0, s);
    prefetch("cuMemPrefetchAsync/device-memory", device, MIB(2), MC_MEM_LOCATION_TYPE_DEVICE, 0, s);
    prefetch("cuMemPrefetchAsync/unknown", (void *)0x1000, 4096, MC_MEM_LOCATION_TYPE_DEVICE, 0, s);
    prefetch("cuMemPrefetchAsync/zero-length", m, 0, MC_MEM_LOCATION_TYPE_DEVICE, 0, s);
    prefetch("cuMemPrefetchAsync/past-end", (char *)m + MIB(8) - 4096, 8192,
             MC_MEM_LOCATION_TYPE_DEVICE, 0, s);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    PARITY_SECTION("cuMemFree/managed/prefetched") {
        PARITY_CHECK(mc_free(ctx, m) == MC_OK);
    }

    PARITY_CHECK(mc_free(ctx, piece) == MC_OK);
    PARITY_CHECK(mc_free(ctx, device) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big[0]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big[1]) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s2) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
