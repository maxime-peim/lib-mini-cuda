/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pool_reuse.mc.c — libmc's twin of mem_pool_reuse.c: the same sections,
 * made with libmc's nearest calls.
 *
 *   cuMemGetDefaultMemPool        ->  mc_device_mem_pool
 *   cuMemAllocAsync               ->  mc_malloc_async
 *   cuMemFreeAsync                ->  mc_free_async
 *   cuMemPoolGet/SetAttribute     ->  mc_mem_pool_get/set_attribute
 *   cuMemPoolTrimTo               ->  mc_mem_pool_trim_to
 *   cuCtxSynchronize              ->  mc_stream_synchronize on each stream
 *   cuMemFree                     ->  mc_free
 *
 * A pointer result prints the CUDA name libcuda gives for NULL.
 */

#define _POSIX_C_SOURCE 200809L

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define KIB(n) ((size_t)(n) << 10)
#define MIB(n) ((size_t)(n) << 20)

#define BUSY MIB(512)

static mc_ctx_t *ctx;
static mc_mem_pool_t *pool;
static void *big[2];

static double now_us(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static unsigned long long attr(mc_mem_pool_attr_t a) {
    uint64_t v = 0;

    if (a <= MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES) {
        int i = 0;

        PARITY_CHECK(mc_mem_pool_get_attribute(pool, a, &i) == MC_OK);
        return (unsigned long long)i;
    }

    PARITY_CHECK(mc_mem_pool_get_attribute(pool, a, &v) == MC_OK);
    return (unsigned long long)v;
}

static void show(const char *label) {
    PARITY_RESULT(label, "reserved %llu (high %llu) used %llu (high %llu)",
                  attr(MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT),
                  attr(MC_MEM_POOL_ATTR_RESERVED_MEM_HIGH), attr(MC_MEM_POOL_ATTR_USED_MEM_CURRENT),
                  attr(MC_MEM_POOL_ATTR_USED_MEM_HIGH));
}

static void set_int(mc_mem_pool_attr_t a, int v) {
    PARITY_CHECK(mc_mem_pool_set_attribute(pool, a, &v) == MC_OK);
}

static void set_policies(int events, int opportunistic, int internal) {
    set_int(MC_MEM_POOL_ATTR_REUSE_FOLLOW_EVENT_DEPENDENCIES, events);
    set_int(MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, opportunistic);
    set_int(MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES, internal);
}

static void *alloc(const char *label, size_t n, mc_stream_t *s) {
    mc_status_t rc;
    void *p = nullptr;

    PARITY_SECTION(label) {
        rc = mc_malloc_async(ctx, n, s, &p);
    }

    /* A failed mc_malloc_async names its status in the result. */
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    printf("%s -> 0x%llx\n", label, (unsigned long long)(uintptr_t)p);
    return p;
}

static void release(const char *label, void *p, mc_stream_t *s) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_free_async(ctx, p, s);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static void sync(const char *label, mc_stream_t *s) {
    double t0 = now_us();

    PARITY_SECTION(label) {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    printf("%s -> %.0f us\n", label, now_us() - t0);
}

static void busy(mc_stream_t *s) {
    PARITY_CHECK(mc_memcpy_async(ctx, big[1], big[0], BUSY, s) == MC_OK);
}

static void cross(const char *label, size_t size, mc_stream_t *s, mc_stream_t *s2, mc_event_t *ev,
                  bool with_event) {
    char l[128];
    void *p;
    void *q;

    snprintf(l, sizeof(l), "%s/alloc-s", label);
    p = alloc(l, size, s);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    busy(s);
    snprintf(l, sizeof(l), "%s/free-busy-s", label);
    release(l, p, s);
    if (with_event) {
        PARITY_CHECK(mc_event_record(ctx, ev, s) == MC_OK);
        PARITY_CHECK(mc_stream_wait_event(ctx, s2, ev) == MC_OK);
    }

    snprintf(l, sizeof(l), "%s/alloc-s2", label);
    q = alloc(l, size, s2);
    snprintf(l, sizeof(l), "%s/reuse", label);
    PARITY_RESULT(l, "%s", q == p ? "reused" : "new block");
    snprintf(l, sizeof(l), "%s/query", label);
    PARITY_RESULT(l, "%s", parity_mc_status(mc_stream_query(ctx, s2)));
    snprintf(l, sizeof(l), "%s/sync-s2", label);
    sync(l, s2);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, q, s2) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s2) == MC_OK);
}

int main(void) {
    mc_stream_t *s;
    mc_stream_t *s2;
    mc_event_t *ev;
    void *p[8];
    void *q;
    void *plain;
    uint64_t threshold;
    mc_status_t rc;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s2) == MC_OK);
    PARITY_CHECK(mc_event_create(ctx, &ev, 0) == MC_OK);
    rc = mc_malloc_device(ctx, BUSY, &big[0]);
    PARITY_CHECK(rc == MC_OK && big[0] != nullptr);
    rc = mc_malloc_device(ctx, BUSY, &big[1]);
    PARITY_CHECK(rc == MC_OK && big[1] != nullptr);
    PARITY_SECTION("cuMemGetDefaultMemPool/first") {
        rc = mc_device_mem_pool(ctx, &pool);
        PARITY_CHECK(rc == MC_OK && pool != nullptr);
    }

    PARITY_SECTION("cuMemGetDefaultMemPool/second") {
        mc_mem_pool_t *again = nullptr;
        rc = mc_device_mem_pool(ctx, &again);
        PARITY_CHECK(rc == MC_OK && again == pool);
    }

    PARITY_SECTION("cuMemPoolGetAttribute/used-high") {
        (void)attr(MC_MEM_POOL_ATTR_USED_MEM_HIGH);
    }

    PARITY_SECTION("cuMemPoolSetAttribute/reuse-opportunistic") {
        set_int(MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 1);
    }

    PARITY_RESULT("cuMemPoolGetAttribute/policies",
                  "events %llu opportunistic %llu internal %llu threshold %llu",
                  attr(MC_MEM_POOL_ATTR_REUSE_FOLLOW_EVENT_DEPENDENCIES),
                  attr(MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC),
                  attr(MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES),
                  attr(MC_MEM_POOL_ATTR_RELEASE_THRESHOLD));
    show("cuMemPoolGetAttribute/fresh");

    p[0] = alloc("cuMemAllocAsync/place/1B", 1, s);
    p[1] = alloc("cuMemAllocAsync/place/1B-again", 1, s);
    p[2] = alloc("cuMemAllocAsync/place/64KiB+1", KIB(64) + 1, s);
    p[3] = alloc("cuMemAllocAsync/place/1MiB", MIB(1), s);
    p[4] = alloc("cuMemAllocAsync/place/2MiB+1", MIB(2) + 1, s);
    p[5] = alloc("cuMemAllocAsync/place/16MiB", MIB(16), s);
    show("cuMemAllocAsync/place/after");
    p[6] = alloc("cuMemAllocAsync/grow/16MiB", MIB(16), s);
    p[7] = alloc("cuMemAllocAsync/grow/64MiB", MIB(64), s);
    show("cuMemAllocAsync/grow/after");

    release("cuMemFreeAsync/same-stream/1MiB", p[3], s);
    q = alloc("cuMemAllocAsync/same-stream/1MiB", MIB(1), s);
    PARITY_RESULT("cuMemAllocAsync/same-stream/1MiB/address", "%s",
                  q == p[3] ? "reused" : "new block");
    release("cuMemFreeAsync/same-stream/again", q, s);
    q = alloc("cuMemAllocAsync/same-stream/512KiB", KIB(512), s);
    PARITY_RESULT("cuMemAllocAsync/same-stream/512KiB/address", "%s",
                  q == p[3] ? "reused" : "new block");
    printf("cuMemAllocAsync/same-stream/512KiB -> 0x%llx (freed 0x%llx)\n",
           (unsigned long long)(uintptr_t)q, (unsigned long long)(uintptr_t)p[3]);
    release("cuMemFreeAsync/same-stream/512KiB", q, s);
    sync("cuStreamSynchronize/after-same-stream", s);

    cross("cross/default", MIB(4), s, s2, ev, false);
    set_policies(1, 0, 1);
    cross("cross/internal-only", MIB(4), s, s2, ev, false);
    set_policies(1, 1, 0);
    cross("cross/opportunistic-only", MIB(4), s, s2, ev, false);
    set_policies(1, 0, 0);
    cross("cross/events-only/no-event", MIB(4), s, s2, ev, false);
    cross("cross/events-only/event", MIB(4), s, s2, ev, true);
    set_policies(0, 0, 0);
    cross("cross/none/event", MIB(4), s, s2, ev, true);
    set_policies(1, 1, 1);

    for (int i = 0; i < 8; i++) {
        if (i != 3) {
            release("cuMemFreeAsync/all", p[i], s);
        }
    }

    show("cuMemFreeAsync/all/before-sync");
    sync("cuStreamSynchronize/threshold-0", s);
    show("cuStreamSynchronize/threshold-0/after");
    threshold = UINT64_MAX;
    PARITY_CHECK(mc_mem_pool_set_attribute(pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD, &threshold) ==
                 MC_OK);
    p[0] = alloc("cuMemAllocAsync/threshold-max/64MiB", MIB(64), s);
    release("cuMemFreeAsync/threshold-max/64MiB", p[0], s);
    sync("cuStreamSynchronize/threshold-max", s);
    show("cuStreamSynchronize/threshold-max/after");
    PARITY_SECTION("cuCtxSynchronize/threshold-max") {
        PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, s2) == MC_OK);
    }

    show("cuCtxSynchronize/threshold-max/after");
    PARITY_SECTION("cuMemPoolTrimTo/1MiB") {
        PARITY_CHECK(mc_mem_pool_trim_to(pool, MIB(1)) == MC_OK);
    }

    show("cuMemPoolTrimTo/1MiB/after");
    PARITY_SECTION("cuMemPoolTrimTo/0") {
        PARITY_CHECK(mc_mem_pool_trim_to(pool, 0) == MC_OK);
    }

    show("cuMemPoolTrimTo/0/after");
    threshold = 0;
    PARITY_CHECK(mc_mem_pool_set_attribute(pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD, &threshold) ==
                 MC_OK);

    q = nullptr;
    PARITY_SECTION("cuMemAllocAsync/zero") {
        rc = mc_malloc_async(ctx, 0, s, &q);
    }

    PARITY_RESULT("cuMemAllocAsync/zero", "%s %s", parity_mc_status(rc),
                  q != nullptr ? "pointer" : "null");
    q = nullptr;
    PARITY_SECTION("cuMemAllocFromPoolAsync/zero") {
        rc = mc_malloc_from_pool_async(pool, 0, s, &q);
    }

    PARITY_RESULT("cuMemAllocFromPoolAsync/zero", "%s %s", parity_mc_status(rc),
                  q != nullptr ? "pointer" : "null");
    q = alloc("cuMemAllocAsync/null-stream", MIB(1), nullptr);
    release("cuMemFreeAsync/null-stream", q, nullptr);
    release("cuMemFreeAsync/unknown", (void *)0x1000, s);
    q = alloc("cuMemAllocAsync/double-free", MIB(1), s);
    release("cuMemFreeAsync/double-free/first", q, s);
    release("cuMemFreeAsync/double-free/second", q, s);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    rc = mc_malloc_device(ctx, MIB(1), &plain);
    PARITY_CHECK(rc == MC_OK && plain != nullptr);
    release("cuMemFreeAsync/cuMemAlloc-pointer", plain, s);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    q = alloc("cuMemAllocAsync/for-cuMemFree", MIB(1), s);
    PARITY_SECTION("cuMemFree/async-pointer") {
        rc = mc_free(ctx, q);
    }

    PARITY_RESULT("cuMemFree/async-pointer", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    show("cuMemFree/async-pointer/end");

    PARITY_CHECK(mc_free(ctx, big[0]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big[1]) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, ev) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s2) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
