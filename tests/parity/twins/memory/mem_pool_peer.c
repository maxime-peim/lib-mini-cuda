/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pool_peer.mc.c — mem_pool_peer.c against libmc.
 *
 *   cuDevicePrimaryCtxRetain / Release  ->  mc_init_ex (device 1) / mc_fini
 *   cuMemPoolCreate / Destroy           ->  mc_mem_pool_create / destroy
 *   cuMemPoolSetAccess / GetAccess      ->  mc_mem_pool_set_access / get_access
 *   cuMemAllocFromPoolAsync, cuMemFreeAsync
 *                                       ->  mc_malloc_from_pool_async, mc_free_async
 *   cuMemsetD32Async, cuMemcpyDtoHAsync ->  mc_memcpy_async through pinned memory
 *   cuMemAllocHost                      ->  mc_malloc_host
 *
 * Needs two GPUs visible; the pools are on ordinal 0.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MIB(n) ((size_t)(n) << 20)

static mc_mem_pool_t *pool;

static mc_mem_access_desc_t desc(mc_mem_location_type_t type, int id, uint32_t flags) {
    return (mc_mem_access_desc_t){.location = {.type = type, .id = id}, .flags = flags};
}

static void set_on(mc_mem_pool_t *on, const char *label, int dev, uint32_t flags) {
    mc_mem_access_desc_t d = desc(MC_MEM_LOCATION_TYPE_DEVICE, dev, flags);
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_pool_set_access(on, &d, 1);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static void set(const char *label, int dev, uint32_t flags) {
    set_on(pool, label, dev, flags);
}

static void set_many(mc_mem_pool_t *on, const char *label, const mc_mem_access_desc_t *d,
                     size_t n) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_pool_set_access(on, d, n);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static void get_on(mc_mem_pool_t *on, const char *label, int dev) {
    mc_mem_location_t loc = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = dev};
    uint32_t f = 0;
    mc_status_t rc = mc_mem_pool_get_access(on, &loc, &f);

    PARITY_RESULT(label, "%s flags %d", parity_mc_status(rc), (int)f);
}

static void get(const char *label, int dev) {
    mc_mem_location_t loc = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = dev};
    uint32_t f = 0;
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_pool_get_access(pool, &loc, &f);
    }

    PARITY_RESULT(label, "%s flags %d", parity_mc_status(rc), (int)f);
}

int main(void) {
    mc_ctx_t *ctx0;
    mc_ctx_t *ctx1;
    mc_stream_t *s0;
    mc_stream_t *s1;
    mc_init_params_t on1 = {
        .size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES, .device = 1};
    mc_mem_pool_props_t props = {};
    void *p;
    void *q = nullptr;
    void *r;
    void *fill;
    void *host_check;
    mc_mem_pool_t *pool2;
    int n = 0;
    mc_status_t rc;

    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&n) == MC_OK);
    PARITY_CHECK(n >= 2);
    PARITY_CHECK(parity_mc_init(&ctx0) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx0, &s0) == MC_OK);
    PARITY_CHECK(mc_mem_pool_create(ctx0, &props, &pool) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, MIB(1), s0, &p) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx0, MIB(1), &fill) == MC_OK);
    for (size_t i = 0; i < MIB(1) / 4; i++) {
        ((uint32_t *)fill)[i] = 0x5a5a5a5a;
    }

    PARITY_CHECK(mc_memcpy_async(ctx0, p, fill, MIB(1), s0) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);

    /* Before the peer's context exists. */
    get("cuMemPoolGetAccess/peer/initial", 1);
    set("cuMemPoolSetAccess/peer/rw/no-peer-ctx", 1, MC_POINTER_ACCESS_READWRITE);
    get("cuMemPoolGetAccess/peer/after-rw", 1);

    PARITY_SECTION("cuDevicePrimaryCtxRetain/peer-after-grant") {
        PARITY_CHECK(mc_init_ex(&ctx1, &on1) == MC_OK);
    }

    PARITY_SECTION("cuMemAllocFromPoolAsync/peer-rw/grow") {
        rc = mc_malloc_from_pool_async(pool, MIB(48), s0, &q);
    }

    PARITY_RESULT("cuMemAllocFromPoolAsync/peer-rw/grow", "%s", parity_mc_status(rc));

    /* The peer reads the pool's memory, on its own stream. */
    PARITY_CHECK(mc_stream_create(ctx1, &s1) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx1, 4, &host_check) == MC_OK);
    *(uint32_t *)host_check = 0;
    PARITY_SECTION("cuMemcpyDtoHAsync/peer-reads-pool") {
        rc = mc_memcpy_async(ctx1, host_check, p, 4, s1);
        if (rc == MC_OK) {
            rc = mc_stream_synchronize(ctx1, s1);
        }
    }

    PARITY_RESULT("cuMemcpyDtoHAsync/peer-reads-pool", "%s", parity_mc_status(rc));
    printf("cuMemcpyDtoHAsync/peer-reads-pool -> value 0x%x\n", *(uint32_t *)host_check);

    set("cuMemPoolSetAccess/peer/read", 1, MC_POINTER_ACCESS_READ);
    get("cuMemPoolGetAccess/peer/after-read", 1);
    set("cuMemPoolSetAccess/peer/none", 1, MC_POINTER_ACCESS_NONE);
    get("cuMemPoolGetAccess/peer/after-none", 1);
    set("cuMemPoolSetAccess/peer/rw-again", 1, MC_POINTER_ACCESS_READWRITE);

    set("cuMemPoolSetAccess/own/read", 0, MC_POINTER_ACCESS_READ);
    get("cuMemPoolGetAccess/own/after-read", 0);
    set("cuMemPoolSetAccess/own/none", 0, MC_POINTER_ACCESS_NONE);
    set("cuMemPoolSetAccess/own/flags-2", 0, 2);
    get("cuMemPoolGetAccess/own/after-none", 0);

    /* A second pool, granted to the peer while the first holds access. */
    PARITY_CHECK(mc_mem_pool_create(ctx0, &props, &pool2) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(pool2, MIB(1), s0, &r) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    set_on(pool2, "cuMemPoolSetAccess/pool2/peer/rw", 1, MC_POINTER_ACCESS_READWRITE);
    set_on(pool2, "cuMemPoolSetAccess/pool2/peer/none", 1, MC_POINTER_ACCESS_NONE);
    set_on(pool2, "cuMemPoolSetAccess/pool2/peer/rw-again", 1, MC_POINTER_ACCESS_READWRITE);
    PARITY_CHECK(mc_free_async(ctx0, r, s0) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    PARITY_SECTION("cuMemPoolDestroy/pool2/peer-rw") {
        PARITY_CHECK(mc_mem_pool_destroy(pool2) == MC_OK);
    }

    PARITY_CHECK(mc_free(ctx1, host_check) == MC_OK);
    PARITY_SECTION("cuDevicePrimaryCtxRelease/peer-while-granted") {
        PARITY_CHECK(mc_fini(ctx1) == MC_OK);
    }

    PARITY_SECTION("cuMemFreeAsync/peer-rw") {
        PARITY_CHECK(mc_free_async(ctx0, q, s0) == MC_OK);
        PARITY_CHECK(mc_free_async(ctx0, p, s0) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/peer-rw") {
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    }

    PARITY_SECTION("cuMemPoolDestroy/peer-rw") {
        PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
    }

    /* Several descriptors per call, on a third pool. */
    {
        const mc_mem_location_type_t D = MC_MEM_LOCATION_TYPE_DEVICE;
        const uint32_t RW = MC_POINTER_ACCESS_READWRITE;
        const uint32_t RO = MC_POINTER_ACCESS_READ;
        const uint32_t NO = MC_POINTER_ACCESS_NONE;
        mc_mem_pool_t *pool3;
        void *t;
        mc_mem_access_desc_t both_rw[] = {desc(D, 0, RW), desc(D, 1, RW)};
        mc_mem_access_desc_t none_then_bad[] = {desc(D, 1, NO), desc(D, 0, RO)};
        mc_mem_access_desc_t peer_rw[] = {desc(D, 1, RW)};
        mc_mem_access_desc_t bad_then_none[] = {desc(D, 0, RO), desc(D, 1, NO)};
        mc_mem_access_desc_t none_then_dev7[] = {desc(D, 1, NO), desc(D, 7, RW)};
        mc_mem_access_desc_t host[] = {desc(MC_MEM_LOCATION_TYPE_HOST, 0, RW)};
        mc_mem_access_desc_t twice[] = {desc(D, 1, RW), desc(D, 1, NO)};

        PARITY_CHECK(mc_mem_pool_create(ctx0, &props, &pool3) == MC_OK);
        PARITY_CHECK(mc_malloc_from_pool_async(pool3, MIB(1), s0, &t) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
        set_many(pool3, "cuMemPoolSetAccess/array/count-0", both_rw, 0);
        set_many(pool3, "cuMemPoolSetAccess/array/null", nullptr, 1);
        set_many(pool3, "cuMemPoolSetAccess/array/own-peer-rw", both_rw, 2);
        get_on(pool3, "cuMemPoolGetAccess/array/after-own-peer-rw", 1);
        {
            void *big;

            PARITY_SECTION("cuMemAllocFromPoolAsync/array/grow-3") {
                rc = mc_malloc_from_pool_async(pool3, MIB(80), s0, &big);
            }

            PARITY_RESULT("cuMemAllocFromPoolAsync/array/grow-3", "%s", parity_mc_status(rc));
            PARITY_CHECK(mc_free_async(ctx0, big, s0) == MC_OK);
        }

        set_many(pool3, "cuMemPoolSetAccess/array/peer-none-own-read", none_then_bad, 2);
        get_on(pool3, "cuMemPoolGetAccess/array/after-peer-none-own-read", 1);
        set_many(pool3, "cuMemPoolSetAccess/array/peer-rw", peer_rw, 1);
        set_many(pool3, "cuMemPoolSetAccess/array/own-read-peer-none", bad_then_none, 2);
        get_on(pool3, "cuMemPoolGetAccess/array/after-own-read-peer-none", 1);
        set_many(pool3, "cuMemPoolSetAccess/array/peer-none-dev7", none_then_dev7, 2);
        get_on(pool3, "cuMemPoolGetAccess/array/after-peer-none-dev7", 1);
        set_many(pool3, "cuMemPoolSetAccess/array/host", host, 1);
        set_many(pool3, "cuMemPoolSetAccess/array/peer-rw-none", twice, 2);
        get_on(pool3, "cuMemPoolGetAccess/array/after-peer-rw-none", 1);
        {
            mc_mem_location_t dev7 = {.type = D, .id = 7};
            mc_mem_location_t hostloc = {.type = MC_MEM_LOCATION_TYPE_HOST, .id = 0};
            uint32_t f = 0;

            rc = mc_mem_pool_get_access(pool3, &dev7, &f);
            PARITY_RESULT("cuMemPoolGetAccess/array/dev7", "%s flags %d", parity_mc_status(rc),
                          (int)f);
            f = 0;
            rc = mc_mem_pool_get_access(pool3, &hostloc, &f);
            PARITY_RESULT("cuMemPoolGetAccess/array/host", "%s flags %d", parity_mc_status(rc),
                          (int)f);
            f = 0;
            rc = mc_mem_pool_get_access(pool3, nullptr, &f);
            PARITY_RESULT("cuMemPoolGetAccess/array/null-location", "%s flags %d",
                          parity_mc_status(rc), (int)f);
        }

        PARITY_CHECK(mc_free_async(ctx0, t, s0) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
        PARITY_SECTION("cuMemPoolDestroy/array") {
            PARITY_CHECK(mc_mem_pool_destroy(pool3) == MC_OK);
        }
    }

    PARITY_CHECK(mc_free(ctx0, fill) == MC_OK);
    PARITY_CHECK(mc_fini(ctx0) == MC_OK);
    return 0;
}
