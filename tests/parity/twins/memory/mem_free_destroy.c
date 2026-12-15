/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_free_destroy.mc.c — mem_free_destroy.c against libmc.
 *
 *   cuMemAllocAsync      ->  mc_malloc_async
 *   cuMemAlloc           ->  mc_malloc_device
 *   cuMemFreeAsync       ->  mc_free_async
 *   cuMemcpyDtoDAsync    ->  mc_memcpy_async
 *   cuStreamDestroy      ->  mc_stream_destroy
 *   cuMemPoolTrimTo      ->  mc_mem_pool_trim_to
 *   cuCtxSynchronize     ->  mc_stream_synchronize on each live stream
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <time.h>

#define MIB(n) ((size_t)(n) << 20)
#define BUSY MIB(512)

static mc_ctx_t *ctx;
static void *src;
static void *dst;
static mc_mem_pool_t *pool;
static mc_stream_t *other;

/* Spin 100 ms, long past a 1 MiB copy: the GPU is idle afterwards. */
static void wait_idle(void) {
    struct timespec t0;
    struct timespec t;

    timespec_get(&t0, TIME_UTC);
    do {
        timespec_get(&t, TIME_UTC);
    } while ((t.tv_sec - t0.tv_sec) * 1000000000L + (t.tv_nsec - t0.tv_nsec) < 100000000L);
}

static unsigned long long attr(mc_mem_pool_attr_t a) {
    uint64_t v = 0;

    PARITY_CHECK(mc_mem_pool_get_attribute(pool, a, &v) == MC_OK);
    return (unsigned long long)v;
}

static void state(const char *label) {
    PARITY_RESULT(label, "reserved %llu used %llu", attr(MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT),
                  attr(MC_MEM_POOL_ATTR_USED_MEM_CURRENT));
}

static void ctx_sync(void) {
    PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, other) == MC_OK);
}

static mc_stream_t *stream(void) {
    mc_stream_t *s;

    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    return s;
}

static void *device(size_t n) {
    void *p = nullptr;

    PARITY_CHECK(mc_malloc_device(ctx, n, &p) == MC_OK && p != nullptr);
    return p;
}

int main(void) {
    mc_stream_t *s;
    void *p;
    void *big_src;
    void *big_dst;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_device_mem_pool(ctx, &pool) == MC_OK);
    src = device(MIB(1));
    dst = device(MIB(1));
    big_src = device(BUSY);
    big_dst = device(BUSY);
    other = stream();
    PARITY_CHECK(mc_memcpy_async(ctx, dst, src, MIB(1), other) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, other) == MC_OK);

    /* pool/: a default-pool block freed on s, then s destroyed. */
    s = stream();
    PARITY_SECTION("pool/alloc") {
        PARITY_CHECK(mc_malloc_async(ctx, MIB(1), s, &p) == MC_OK);
    }

    PARITY_CHECK(mc_memcpy_async(ctx, p, src, MIB(1), s) == MC_OK);
    PARITY_SECTION("pool/free") {
        PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    }

    wait_idle();
    state("pool/before-destroy");
    PARITY_SECTION("pool/destroy") {
        PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    }

    state("pool/destroy");
    PARITY_SECTION("pool/sync-other") {
        PARITY_CHECK(mc_stream_synchronize(ctx, other) == MC_OK);
    }

    state("pool/sync-other");
    PARITY_SECTION("pool/ctx-sync") {
        ctx_sync();
    }

    state("pool/ctx-sync");
    PARITY_SECTION("pool/trim") {
        PARITY_CHECK(mc_mem_pool_trim_to(pool, 0) == MC_OK);
    }

    state("pool/trim");

    /* alloc/: a mc_malloc_device pointer freed on s, its free run, s destroyed. */
    s = stream();
    p = device(MIB(1));
    PARITY_CHECK(mc_memcpy_async(ctx, p, src, MIB(1), s) == MC_OK);
    PARITY_SECTION("alloc/free") {
        PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    }

    wait_idle();
    PARITY_SECTION("alloc/destroy") {
        PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    }

    PARITY_SECTION("alloc/sync-other") {
        PARITY_CHECK(mc_stream_synchronize(ctx, other) == MC_OK);
    }

    PARITY_SECTION("alloc/ctx-sync") {
        ctx_sync();
    }

    /* running/: the free behind a long copy, s destroyed while it runs. */
    s = stream();
    p = device(MIB(1));
    PARITY_CHECK(mc_memcpy_async(ctx, big_dst, big_src, BUSY, s) == MC_OK);
    PARITY_SECTION("running/free") {
        PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    }

    PARITY_SECTION("running/destroy") {
        PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    }

    wait_idle();
    PARITY_SECTION("running/sync-other") {
        PARITY_CHECK(mc_stream_synchronize(ctx, other) == MC_OK);
    }

    PARITY_SECTION("running/ctx-sync") {
        ctx_sync();
    }

    /* pool-running/: a pool block freed behind a long copy, s destroyed while
     * it runs. */
    s = stream();
    PARITY_CHECK(mc_malloc_async(ctx, MIB(1), s, &p) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, big_dst, big_src, BUSY, s) == MC_OK);
    PARITY_SECTION("pool-running/free") {
        PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    }

    PARITY_SECTION("pool-running/destroy") {
        PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    }

    state("pool-running/destroy");
    wait_idle();
    PARITY_SECTION("pool-running/sync-other") {
        PARITY_CHECK(mc_stream_synchronize(ctx, other) == MC_OK);
    }

    state("pool-running/sync-other");
    PARITY_SECTION("pool-running/ctx-sync") {
        ctx_sync();
    }

    state("pool-running/ctx-sync");
    PARITY_SECTION("pool-running/trim") {
        PARITY_CHECK(mc_mem_pool_trim_to(pool, 0) == MC_OK);
    }

    state("pool-running/trim");

    /* alive/: the pointer free on s, s kept. */
    s = stream();
    p = device(MIB(1));
    PARITY_CHECK(mc_memcpy_async(ctx, p, src, MIB(1), s) == MC_OK);
    PARITY_SECTION("alive/free") {
        PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    }

    wait_idle();
    PARITY_SECTION("alive/sync-other") {
        PARITY_CHECK(mc_stream_synchronize(ctx, other) == MC_OK);
    }

    PARITY_SECTION("alive/sync-own") {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);

    PARITY_CHECK(mc_stream_destroy(ctx, other) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big_dst) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big_src) == MC_OK);
    PARITY_CHECK(mc_free(ctx, dst) == MC_OK);
    PARITY_CHECK(mc_free(ctx, src) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
