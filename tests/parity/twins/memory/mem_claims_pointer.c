/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_claims_pointer.c — libcuda-research's probes/memory/mem_claims_pointer.c
 * against libmc: the pointer-attribute and stream-ordered allocation claims
 * of the memory cards.  Same sections, same labels, same order, same printed
 * results.
 *
 *   cuInit / cuDeviceGet / cuDevicePrimaryCtxRetain  ->  mc_driver_init,
 *                                                         mc_device_primary_ctx_retain
 *   cuDevicePrimaryCtxRelease                        ->  mc_device_primary_ctx_release
 *   cuCtxSetCurrent(c)                               ->  dropped: every call names its
 *                                                         context.  "No current
 *                                                         context" is a NULL ctx.
 *   cuMemAlloc / cuMemAllocHost / cuMemHostRegister  ->  mc_malloc_device / mc_malloc_host /
 *                                                         mc_host_register
 *   cuPointerGetAttribute(s), cuPointerSetAttribute  ->  mc_pointer_get_attribute(s),
 *                                                         mc_pointer_set_attribute
 *   cuMemAllocAsync / cuMemAllocFromPoolAsync        ->  mc_malloc_async /
 * mc_malloc_from_pool_async cuMemFreeAsync / cuMemFree                       ->  mc_free_async /
 * mc_free cuDeviceGetDefaultMemPool                        ->  mc_device_mem_pool cuMemPoolCreate /
 * cuMemPoolDestroy               ->  mc_mem_pool_create / mc_mem_pool_destroy cuStreamCreate /
 * Destroy / Query / Synchronize   ->  mc_stream_create / destroy / query / synchronize
 *   cuEventCreate / Record / Destroy                 ->  mc_event_create / record / destroy
 *   cuStreamWaitEvent                                ->  mc_stream_wait_event
 *
 * Deviations, each at its use:
 *   - The busy streams.  libcuda holds a stream behind cuStreamWaitValue32 on
 *     a gate the probe opens later.  libmc has no wait-value call, so a busy
 *     stream is a 512 MiB device-to-device mc_memcpy_async (as mem_batch and
 *     mem_free_destroy do), which ends by itself and is not gated.  The
 *     "not ready" results rely on the copy still running when the probe asks;
 *     open_gate() and the gate are gone, and release() is a synchronize.
 *   - cuMemsetD8Async has no libmc counterpart.  Its 0x5a fill is an
 *     mc_memcpy_async from a pinned buffer of the same bytes.
 *   - cuMemcpyHtoD from pageable memory.  mc_memcpy takes only mc_malloc_* or
 *     registered memory, so the copy's source is mc_malloc_host.
 *   - cuMemPoolCreate takes a location.  libmc's pool is the context's device's,
 *     so the device-1 pool is made on ctx1.
 *   - The gate's cuMemHostAlloc(DEVICEMAP) is not needed without the gate.
 *
 * Return codes are printed, not checked.
 */

#define _POSIX_C_SOURCE 200809L /* nanosleep, pthread */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MIB(n) ((size_t)(n) << 20)
#define KIB(n) ((size_t)(n) << 10)

/* The size of a busy stream's copy: long enough to still run when probed. */
#define BUSY MIB(512)

static void *busy_src;
static void *busy_dst;

/* Hold `s` busy for a while: a device-to-device copy queued on it. */
static void busy(mc_ctx_t *ctx, mc_stream_t *s) {
    PARITY_CHECK(mc_memcpy_async(ctx, busy_dst, busy_src, BUSY, s) == MC_OK);
}

/* 100 us, for polling a stream or a thread. */
static void nap(void) {
    struct timespec t = {0, 100000};

    nanosleep(&t, nullptr);
}

/* The stream's work is finished. */
static void release(mc_ctx_t *ctx, mc_stream_t *s) {
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
}

/* A sync copy from pinned memory, run on a thread so the probe can call
 * cuPointerSetAttribute while the copy is still in progress. */
struct copy_arg {
    mc_ctx_t *ctx;
    void *dst;
    void *src;
    size_t n;
    volatile int started;
    volatile int done;
    mc_status_t rc;
};

static void *copy_thread(void *p) {
    struct copy_arg *a = p;

    a->started = 1;
    a->rc = mc_memcpy(a->ctx, a->dst, a->src, a->n);
    a->done = 1;
    return nullptr;
}

/* 1 when `id` differs from the first `n` of `ids`. */
static int id_is_fresh(const uint64_t *ids, int n, uint64_t id) {
    int fresh = 1;

    for (int i = 0; i < n; i++) {
        fresh &= ids[i] != id;
    }

    return fresh;
}

static mc_mem_pool_t *make_pool(mc_ctx_t *ctx) {
    mc_mem_pool_props_t props = {};
    mc_mem_pool_t *pool = nullptr;

    PARITY_CHECK(mc_mem_pool_create(ctx, &props, &pool) == MC_OK);
    return pool;
}

int main(void) {
    mc_ctx_t *ctx0 = nullptr;
    mc_ctx_t *ctx1 = nullptr;
    mc_stream_t *s0;
    mc_stream_t *s1;
    mc_stream_t *s2;
    mc_stream_t *s1d = nullptr;
    mc_mem_pool_t *defpool0;
    mc_mem_pool_t *defpool1 = nullptr;
    mc_mem_pool_t *pool0;
    mc_mem_pool_t *pool1 = nullptr;
    void *dev_mem;
    void *reg_dev = nullptr;
    void *a;
    void *b;
    void *p;
    void *q;
    mc_status_t rc;
    void *host_mem;
    void *reg_mem;
    int ndev = 0;

    alarm(300);
    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&ndev) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_retain(&ctx0, 0) == MC_OK);
    if (ndev >= 2) {
        PARITY_CHECK(mc_device_primary_ctx_retain(&ctx1, 1) == MC_OK);
    }

    PARITY_CHECK(mc_stream_create(ctx0, &s0) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx0, &s1) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx0, &s2) == MC_OK);
    PARITY_CHECK(mc_device_mem_pool(ctx0, &defpool0) == MC_OK);
    pool0 = make_pool(ctx0);
    PARITY_CHECK(mc_malloc_device(ctx0, BUSY, &busy_src) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx0, BUSY, &busy_dst) == MC_OK);

    /* ---- cuPointerGetAttribute: device, pinned and registered memory ---- */
    PARITY_CHECK(mc_malloc_device(ctx0, MIB(2), &dev_mem) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx0, KIB(64), &host_mem) == MC_OK);
    reg_mem = aligned_alloc(KIB(64), KIB(64));
    PARITY_CHECK(reg_mem != nullptr);
    PARITY_CHECK(mc_host_register(ctx0, reg_mem, KIB(64), 0) == MC_OK);

    const struct {
        const char *name;
        const void *p;
    } kinds[] = {
        {"device", (char *)dev_mem + 100},
        {"host", (char *)host_mem + 100},
        {"registered", (char *)reg_mem + 100},
    };

    char label[128];
    for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
        uint64_t dp = 0;
        void *hp = nullptr;
        mc_ctx_t *c = nullptr;

        /* claim 3: the device pointer equals ptr */
        snprintf(label, sizeof(label), "cuPointerGetAttribute/device-pointer/%s/equals-ptr",
                 kinds[k].name);
        PARITY_SECTION(label) {
            rc = mc_pointer_get_attribute(ctx0, kinds[k].p, MC_POINTER_ATTR_DEVICE_POINTER, &dp);
        }

        PARITY_RESULT(label, "%s equals-ptr %d", parity_mc_status(rc),
                      rc == MC_OK && dp == (uint64_t)(uintptr_t)kinds[k].p);

        /* claim 5: the host pointer equals ptr (device memory has none) */
        snprintf(label, sizeof(label), "cuPointerGetAttribute/host-pointer/%s/equals-ptr",
                 kinds[k].name);
        PARITY_SECTION(label) {
            rc = mc_pointer_get_attribute(ctx0, kinds[k].p, MC_POINTER_ATTR_HOST_POINTER, &hp);
        }

        PARITY_RESULT(label, "%s equals-ptr %d", parity_mc_status(rc),
                      rc == MC_OK && hp == kinds[k].p);

        /* claim 9: the context is the one the memory was allocated in */
        snprintf(label, sizeof(label), "cuPointerGetAttribute/context/%s/equals-ctx",
                 kinds[k].name);
        PARITY_SECTION(label) {
            rc = mc_pointer_get_attribute(ctx0, kinds[k].p, MC_POINTER_ATTR_CONTEXT, &c);
        }

        PARITY_RESULT(label, "%s equals-ctx %d", parity_mc_status(rc), c == ctx0);
    }

    /* claim 14: buffer IDs.  Each round frees the last buffer and allocates
     * one more; the last query is compared against every ID seen before. */
    {
        uint64_t ids[8];
        uint64_t id = 0;
        int n = 0;

        for (int round = 0; round < 4; round++) {
            PARITY_CHECK(mc_malloc_device(ctx0, KIB(4), &p) == MC_OK);
            if (round < 3) {
                PARITY_CHECK(mc_pointer_get_attribute(ctx0, p, MC_POINTER_ATTR_BUFFER_ID, &id) ==
                             MC_OK);
                ids[n++] = id;
                PARITY_CHECK(mc_free(ctx0, p) == MC_OK);
            } else {
                PARITY_SECTION("cuPointerGetAttribute/buffer-id/reuse-after-free") {
                    rc = mc_pointer_get_attribute(ctx0, p, MC_POINTER_ATTR_BUFFER_ID, &id);
                }

                int fresh = id_is_fresh(ids, n, id);

                PARITY_RESULT("cuPointerGetAttribute/buffer-id/reuse-after-free", "%s new-id %d",
                              parity_mc_status(rc), fresh);
                PARITY_CHECK(mc_free(ctx0, p) == MC_OK);
            }
        }

        /* two live allocations of different kinds have different IDs */
        PARITY_CHECK(mc_malloc_device(ctx0, KIB(4), &a) == MC_OK);
        PARITY_CHECK(mc_malloc_device(ctx0, KIB(4), &b) == MC_OK);
        uint64_t ia = 0;
        uint64_t ib = 0;
        mc_status_t ra;
        mc_status_t rb;
        PARITY_SECTION("cuPointerGetAttribute/buffer-id/distinct-live") {
            ra = mc_pointer_get_attribute(ctx0, a, MC_POINTER_ATTR_BUFFER_ID, &ia);
            rb = mc_pointer_get_attribute(ctx0, b, MC_POINTER_ATTR_BUFFER_ID, &ib);
        }

        PARITY_RESULT("cuPointerGetAttribute/buffer-id/distinct-live", "%s distinct %d",
                      parity_mc_status(ra != MC_OK ? ra : rb), ia != ib);
        PARITY_CHECK(mc_free(ctx0, a) == MC_OK);
        PARITY_CHECK(mc_free(ctx0, b) == MC_OK);
    }

    /* claim 19: MEMPOOL_HANDLE names the pool an async allocation came from */
    {
        mc_mem_pool_t *mp = nullptr;

        PARITY_CHECK(mc_malloc_async(ctx0, MIB(1), s0, &p) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
        PARITY_SECTION("cuPointerGetAttribute/mempool-handle/async-default") {
            rc = mc_pointer_get_attribute(ctx0, p, MC_POINTER_ATTR_MEMPOOL_HANDLE, &mp);
        }

        PARITY_RESULT("cuPointerGetAttribute/mempool-handle/async-default", "%s equals-pool %d",
                      parity_mc_status(rc), mp == defpool0);
        PARITY_CHECK(mc_free_async(ctx0, p, s0) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);

        PARITY_CHECK(mc_malloc_from_pool_async(pool0, MIB(1), s0, &q) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
        mp = nullptr;
        PARITY_SECTION("cuPointerGetAttribute/mempool-handle/async-created") {
            rc = mc_pointer_get_attribute(ctx0, q, MC_POINTER_ATTR_MEMPOOL_HANDLE, &mp);
        }

        PARITY_RESULT("cuPointerGetAttribute/mempool-handle/async-created", "%s equals-pool %d",
                      parity_mc_status(rc), mp == pool0);
        PARITY_CHECK(mc_free_async(ctx0, q, s0) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    }

    /* claim 22: P2P_TOKENS on device and registered memory, with SYNC_MEMOPS
     * before and after.  Device memory starts with sync set; registered
     * memory starts without it. */
    {
        mc_pointer_p2p_tokens_t tok;
        uint32_t before = 0;
        uint32_t after = 0;
        const void *rp = (char *)reg_mem + 100;

        PARITY_CHECK(mc_pointer_get_attribute(ctx0, rp, MC_POINTER_ATTR_SYNC_MEMOPS, &before) ==
                     MC_OK);
        PARITY_SECTION("cuPointerGetAttribute/p2p-tokens/registered") {
            rc = mc_pointer_get_attribute(ctx0, rp, MC_POINTER_ATTR_P2P_TOKENS, &tok);
        }

        PARITY_CHECK(mc_pointer_get_attribute(ctx0, rp, MC_POINTER_ATTR_SYNC_MEMOPS, &after) ==
                     MC_OK);
        PARITY_RESULT("cuPointerGetAttribute/p2p-tokens/registered",
                      "%s sync-before %u sync-after %u", parity_mc_status(rc), before, after);

        before = after = 0;
        PARITY_CHECK(mc_malloc_device(ctx0, MIB(1), &reg_dev) == MC_OK);
        PARITY_CHECK(
            mc_pointer_get_attribute(ctx0, reg_dev, MC_POINTER_ATTR_SYNC_MEMOPS, &before) == MC_OK);
        PARITY_SECTION("cuPointerGetAttribute/p2p-tokens/device") {
            rc = mc_pointer_get_attribute(ctx0, reg_dev, MC_POINTER_ATTR_P2P_TOKENS, &tok);
        }

        PARITY_CHECK(mc_pointer_get_attribute(ctx0, reg_dev, MC_POINTER_ATTR_SYNC_MEMOPS, &after) ==
                     MC_OK);
        PARITY_RESULT("cuPointerGetAttribute/p2p-tokens/device", "%s sync-before %u sync-after %u",
                      parity_mc_status(rc), before, after);
        PARITY_CHECK(mc_free(ctx0, reg_dev) == MC_OK);
    }

    /* claims 25, 32: cuPointerGetAttributes, unknown pointer and no context.
     * The batch is the two attributes, device pointer and buffer ID. */
    {
        mc_pointer_attr_t attrs[2] = {MC_POINTER_ATTR_DEVICE_POINTER, MC_POINTER_ATTR_BUFFER_ID};
        uint64_t dp = 0;
        uint64_t bid = 0;
        void *data[2] = {&dp, &bid};

        PARITY_SECTION("cuPointerGetAttributes/unknown/status") {
            rc = mc_pointer_get_attributes(ctx0, (void *)0x1000, 2, attrs, data);
        }

        PARITY_RESULT("cuPointerGetAttributes/unknown/status", "%s", parity_mc_status(rc));

        /* libcuda's "no current context" is a NULL context here. */
        PARITY_SECTION("cuPointerGetAttributes/no-ctx/device") {
            rc = mc_pointer_get_attributes(nullptr, (char *)dev_mem + 100, 2, attrs, data);
        }

        PARITY_RESULT("cuPointerGetAttributes/no-ctx/device", "%s", parity_mc_status(rc));
    }

    /* claim 4: a sync copy pending on the region when the attribute is set.
     * The copy runs on a thread; the probe records whether it had finished
     * when cuPointerSetAttribute returned.  libmc's copy source must be
     * mc_malloc_host memory (no pageable path). */
    {
        size_t n = MIB(512);
        void *big;
        pthread_t th;
        uint32_t sync = 1;
        int done_before = 0;
        struct copy_arg arg = {.ctx = ctx0, .n = n};

        PARITY_CHECK(mc_malloc_device(ctx0, n, &big) == MC_OK);
        arg.dst = big;
        PARITY_CHECK(mc_malloc_host(ctx0, n, &arg.src) == MC_OK);
        memset(arg.src, 0x3c, n);
        PARITY_CHECK(pthread_create(&th, nullptr, copy_thread, &arg) == 0);
        while (!arg.started) {
            nap();
        }

        for (int i = 0; i < 200; i++) {
            nap();
        }

        done_before = arg.done;
        PARITY_SECTION("cuPointerSetAttribute/sync-memops/pending-copy") {
            rc = mc_pointer_set_attribute(ctx0, big, MC_POINTER_ATTR_SYNC_MEMOPS, &sync);
        }

        PARITY_RESULT("cuPointerSetAttribute/sync-memops/pending-copy",
                      "%s copy-pending-at-call %d copy-done-at-return %d", parity_mc_status(rc),
                      !done_before, arg.done);
        pthread_join(th, nullptr);
        PARITY_RESULT("cuPointerSetAttribute/sync-memops/pending-copy/copy", "%s",
                      parity_mc_status(arg.rc));
        PARITY_CHECK(mc_free(ctx0, big) == MC_OK);
        PARITY_CHECK(mc_free(ctx0, arg.src) == MC_OK);
    }

    /* claim 1 (cuMemAllocAsync): the call returns while its stream is held */
    busy(ctx0, s1);
    PARITY_SECTION("cuMemAllocAsync/busy-stream/returns-immediately") {
        rc = mc_malloc_async(ctx0, MIB(1), s1, &p);
    }

    PARITY_RESULT("cuMemAllocAsync/busy-stream/returns-immediately", "%s stream-after %s",
                  parity_mc_status(rc), parity_mc_status(mc_stream_query(ctx0, s1)));
    release(ctx0, s1);
    if (rc == MC_OK) {
        PARITY_CHECK(mc_free_async(ctx0, p, s1) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s1) == MC_OK);
    }

    /* claim 4: the default pool of each device holds that device's memory */
    {
        uint32_t mt = MC_MEMORY_TYPE_HOST;
        mc_mem_pool_t *mp = nullptr;
        int ord = 99;

        PARITY_SECTION("cuMemAllocAsync/default-pool/device0") {
            rc = mc_malloc_async(ctx0, MIB(1), s0, &p);
        }

        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
        PARITY_CHECK(mc_pointer_get_attribute(ctx0, p, MC_POINTER_ATTR_MEMPOOL_HANDLE, &mp) ==
                     MC_OK);
        PARITY_CHECK(mc_pointer_get_attribute(ctx0, p, MC_POINTER_ATTR_MEMORY_TYPE, &mt) == MC_OK);
        PARITY_CHECK(mc_pointer_get_attribute(ctx0, p, MC_POINTER_ATTR_DEVICE_ORDINAL, &ord) ==
                     MC_OK);
        PARITY_RESULT("cuMemAllocAsync/default-pool/device0",
                      "%s default-pool %d device-memory %d ordinal-is-device %d",
                      parity_mc_status(rc), mp == defpool0, mt == MC_MEMORY_TYPE_DEVICE, ord == 0);
        PARITY_CHECK(mc_free_async(ctx0, p, s0) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);

        if (ndev >= 2) {
            PARITY_CHECK(mc_device_mem_pool(ctx1, &defpool1) == MC_OK);
            PARITY_CHECK(mc_stream_create(ctx1, &s1d) == MC_OK);
            mp = nullptr;
            PARITY_SECTION("cuMemAllocAsync/default-pool/device1") {
                rc = mc_malloc_async(ctx1, MIB(1), s1d, &p);
            }

            PARITY_CHECK(mc_stream_synchronize(ctx1, s1d) == MC_OK);
            PARITY_CHECK(mc_pointer_get_attribute(ctx1, p, MC_POINTER_ATTR_MEMPOOL_HANDLE, &mp) ==
                         MC_OK);
            PARITY_CHECK(mc_pointer_get_attribute(ctx1, p, MC_POINTER_ATTR_MEMORY_TYPE, &mt) ==
                         MC_OK);
            PARITY_CHECK(mc_pointer_get_attribute(ctx1, p, MC_POINTER_ATTR_DEVICE_ORDINAL, &ord) ==
                         MC_OK);
            PARITY_RESULT("cuMemAllocAsync/default-pool/device1",
                          "%s default-pool %d device-memory %d ordinal-is-device %d",
                          parity_mc_status(rc), mp == defpool1, mt == MC_MEMORY_TYPE_DEVICE,
                          ord == 1);
            PARITY_CHECK(mc_free_async(ctx1, p, s1d) == MC_OK);
            PARITY_CHECK(mc_stream_synchronize(ctx1, s1d) == MC_OK);
        }
    }

    /* claim 7: stream query, then a second stream uses the allocation */
    busy(ctx0, s1);
    PARITY_SECTION("cuMemAllocAsync/cross/query-then-other-stream") {
        rc = mc_malloc_async(ctx0, MIB(1), s1, &p);
    }

    {
        mc_status_t before = mc_stream_query(ctx0, s1);
        int ready_after = 0;
        mc_status_t ms;

        /* libcuda opens its gate here; the busy copy finishes on its own. */
        for (int i = 0; i < 20000 && !ready_after; i++) {
            ready_after = mc_stream_query(ctx0, s1) == MC_OK;
            if (!ready_after) {
                nap();
            }
        }

        /* cuMemsetD8Async(p, 0x5a, MIB(1), s2), as a copy from pinned memory. */
        void *fill = nullptr;
        PARITY_CHECK(mc_malloc_host(ctx0, MIB(1), &fill) == MC_OK);
        memset(fill, 0x5a, MIB(1));
        ms = mc_memcpy_async(ctx0, p, fill, MIB(1), s2);
        if (ms == MC_OK) {
            ms = mc_stream_synchronize(ctx0, s2);
        }

        PARITY_RESULT("cuMemAllocAsync/cross/query-then-other-stream",
                      "%s not-ready-before %d ready-after %d memset %s", parity_mc_status(rc),
                      before == MC_ENOTREADY, ready_after, parity_mc_status(ms));
        if (rc == MC_OK) {
            PARITY_CHECK(mc_free_async(ctx0, p, s2) == MC_OK);
            PARITY_CHECK(mc_stream_synchronize(ctx0, s2) == MC_OK);
        }

        PARITY_CHECK(mc_stream_synchronize(ctx0, s1) == MC_OK);
        PARITY_CHECK(mc_free(ctx0, fill) == MC_OK);
    }

    /* claim 11: default stream, no current context */
    PARITY_SECTION("cuMemAllocAsync/no-ctx/default-stream") {
        rc = mc_malloc_async(nullptr, KIB(4), nullptr, &p);
    }

    PARITY_RESULT("cuMemAllocAsync/no-ctx/default-stream", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        PARITY_CHECK(mc_free_async(ctx0, p, nullptr) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, nullptr) == MC_OK);
    }

    /* claim 13: a request larger than the board */
    PARITY_SECTION("cuMemAllocAsync/oom/64GiB") {
        rc = mc_malloc_async(ctx0, (size_t)64 << 30, s0, &p);
    }

    PARITY_RESULT("cuMemAllocAsync/oom/64GiB", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        PARITY_CHECK(mc_free_async(ctx0, p, s0) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    }

    /* claim 1 (cuMemAllocFromPoolAsync): returns while the stream is held */
    busy(ctx0, s1);
    PARITY_SECTION("cuMemAllocFromPoolAsync/busy-stream/returns-immediately") {
        rc = mc_malloc_from_pool_async(pool0, MIB(1), s1, &p);
    }

    PARITY_RESULT("cuMemAllocFromPoolAsync/busy-stream/returns-immediately", "%s stream-after %s",
                  parity_mc_status(rc), parity_mc_status(mc_stream_query(ctx0, s1)));
    release(ctx0, s1);
    if (rc == MC_OK) {
        PARITY_CHECK(mc_free_async(ctx0, p, s0) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    }

    /* claim 3: a pool on device 1 serves a stream of device 0.  libmc's pool
     * is made on the device's context, here ctx1. */
    if (ndev >= 2) {
        void *op = nullptr;
        int ord = 99;

        pool1 = make_pool(ctx1);
        PARITY_SECTION("cuMemAllocFromPoolAsync/other-device-pool") {
            rc = mc_malloc_from_pool_async(pool1, MIB(1), s0, &op);
        }

        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
        if (rc == MC_OK) {
            PARITY_CHECK(mc_pointer_get_attribute(ctx1, op, MC_POINTER_ATTR_DEVICE_ORDINAL, &ord) ==
                         MC_OK);
        }

        PARITY_RESULT("cuMemAllocFromPoolAsync/other-device-pool", "%s ordinal-is-pool-device %d",
                      parity_mc_status(rc), rc == MC_OK && ord == 1);
        /* The block is ctx1's, so it is freed through ctx1 and its stream; a
         * ctx0 stream does not name it (libmc refuses a stream of another
         * context). */
        if (rc == MC_OK) {
            PARITY_CHECK(mc_free_async(ctx1, op, s1d) == MC_OK);
            PARITY_CHECK(mc_stream_synchronize(ctx1, s1d) == MC_OK);
        }
    }

    /* claim 5: an event on the allocating stream orders a second stream */
    {
        mc_event_t *ev;
        mc_status_t ms = MC_OK;
        int s1_idle = 0;

        PARITY_CHECK(mc_event_create(ctx0, &ev, 0) == MC_OK);
        busy(ctx0, s1);
        PARITY_SECTION("cuMemAllocFromPoolAsync/cross/event-then-other-stream") {
            rc = mc_malloc_from_pool_async(pool0, MIB(1), s1, &p);
        }

        PARITY_CHECK(mc_event_record(ctx0, ev, s1) == MC_OK);
        PARITY_CHECK(mc_stream_wait_event(ctx0, s2, ev) == MC_OK);
        void *fill = nullptr;
        PARITY_CHECK(mc_malloc_host(ctx0, MIB(1), &fill) == MC_OK);
        memset(fill, 0x5a, MIB(1));
        if (rc == MC_OK) {
            ms = mc_memcpy_async(ctx0, p, fill, MIB(1), s2);
        }

        if (ms == MC_OK) {
            ms = mc_stream_synchronize(ctx0, s2);
        }

        s1_idle = mc_stream_query(ctx0, s1) == MC_OK;
        PARITY_RESULT("cuMemAllocFromPoolAsync/cross/event-then-other-stream",
                      "%s memset %s s1-idle-after %d", parity_mc_status(rc), parity_mc_status(ms),
                      s1_idle);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s1) == MC_OK);
        if (rc == MC_OK) {
            PARITY_CHECK(mc_free_async(ctx0, p, s0) == MC_OK);
            PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
        }

        PARITY_CHECK(mc_event_destroy(ctx0, ev) == MC_OK);
        PARITY_CHECK(mc_free(ctx0, fill) == MC_OK);
    }

    /* claim 10: default stream, no current context */
    PARITY_SECTION("cuMemAllocFromPoolAsync/no-ctx/default-stream") {
        rc = mc_malloc_from_pool_async(pool0, KIB(4), nullptr, &p);
    }

    PARITY_RESULT("cuMemAllocFromPoolAsync/no-ctx/default-stream", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        PARITY_CHECK(mc_free_async(ctx0, p, nullptr) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, nullptr) == MC_OK);
    }

    /* cuMemFreeAsync: pointer attributes of a block whose free is pending */
    PARITY_CHECK(mc_malloc_async(ctx0, MIB(1), s0, &p) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    busy(ctx0, s1);
    PARITY_CHECK(mc_free_async(ctx0, p, s1) == MC_OK);
    {
        mc_mem_pool_t *mp = nullptr;
        mc_status_t ar = mc_pointer_get_attribute(ctx0, p, MC_POINTER_ATTR_MEMPOOL_HANDLE, &mp);

        PARITY_RESULT("cuMemFreeAsync/pending/pointer-attribute", "%s", parity_mc_status(ar));
    }

    release(ctx0, s1);

    /* claim 7 (cuMemFreeAsync): default stream, no current context */
    PARITY_CHECK(mc_malloc_device(ctx0, KIB(4), &p) == MC_OK);
    PARITY_SECTION("cuMemFreeAsync/no-ctx/default-stream") {
        rc = mc_free_async(nullptr, p, nullptr);
    }

    PARITY_RESULT("cuMemFreeAsync/no-ctx/default-stream", "%s", parity_mc_status(rc));
    if (rc != MC_OK) {
        PARITY_CHECK(mc_free(ctx0, p) == MC_OK);
    }

    /* cleanup */
    PARITY_CHECK(mc_host_unregister(ctx0, reg_mem) == MC_OK);
    free(reg_mem);
    PARITY_CHECK(mc_free(ctx0, host_mem) == MC_OK);
    PARITY_CHECK(mc_free(ctx0, dev_mem) == MC_OK);
    PARITY_CHECK(mc_free(ctx0, busy_src) == MC_OK);
    PARITY_CHECK(mc_free(ctx0, busy_dst) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx0, s0) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx0, s1) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx0, s2) == MC_OK);
    PARITY_CHECK(mc_mem_pool_destroy(pool0) == MC_OK);
    if (pool1 != nullptr) {
        PARITY_CHECK(mc_mem_pool_destroy(pool1) == MC_OK);
    }

    if (s1d != nullptr) {
        PARITY_CHECK(mc_stream_destroy(ctx1, s1d) == MC_OK);
    }

    if (ctx1 != nullptr) {
        PARITY_CHECK(mc_device_primary_ctx_release(1) == MC_OK);
    }

    PARITY_CHECK(mc_device_primary_ctx_release(0) == MC_OK);
    return 0;
}
