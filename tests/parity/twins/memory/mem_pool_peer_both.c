/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pool_peer_both.mc.c — mem_pool_peer_both.c against libmc.
 *
 *   cuDevicePrimaryCtxRetain            ->  mc_init / mc_init_ex (device 1)
 *   cuMemPoolCreate / Destroy           ->  mc_mem_pool_create / destroy
 *   cuMemPoolSetAccess                  ->  mc_mem_pool_set_access
 *   cuMemAllocFromPoolAsync, cuMemFreeAsync
 *                                       ->  mc_malloc_from_pool_async, mc_free_async
 *
 * Needs two GPUs visible: pool A on ordinal 0 grants 1, pool B on 1 grants 0.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>

#define MIB(n) ((size_t)(n) << 20)

static void set(mc_mem_pool_t *on, const char *label, int dev, uint32_t flags) {
    mc_mem_access_desc_t d = {.location = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = dev},
                              .flags = flags};
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_pool_set_access(on, &d, 1);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static mc_mem_pool_t *make_pool(mc_ctx_t *ctx, mc_stream_t *s, void **p) {
    mc_mem_pool_props_t props = {};
    mc_mem_pool_t *pool;

    PARITY_CHECK(mc_mem_pool_create(ctx, &props, &pool) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, MIB(1), s, p) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    return pool;
}

int main(void) {
    mc_ctx_t *ctx0;
    mc_ctx_t *ctx1;
    mc_stream_t *s0;
    mc_stream_t *s1;
    mc_init_params_t on1 = {
        .size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES, .device = 1};
    void *pa;
    void *pb;
    mc_mem_pool_t *a;
    mc_mem_pool_t *b;
    int n = 0;

    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&n) == MC_OK);
    PARITY_CHECK(n >= 2);
    PARITY_CHECK(parity_mc_init(&ctx0) == MC_OK);
    PARITY_CHECK(mc_init_ex(&ctx1, &on1) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx1, &s1) == MC_OK);
    b = make_pool(ctx1, s1, &pb);
    PARITY_CHECK(mc_stream_create(ctx0, &s0) == MC_OK);
    a = make_pool(ctx0, s0, &pa);

    set(a, "cuMemPoolSetAccess/pair/a-grants-1", 1, MC_POINTER_ACCESS_READWRITE);
    set(b, "cuMemPoolSetAccess/pair/b-grants-0", 0, MC_POINTER_ACCESS_READWRITE);
    set(a, "cuMemPoolSetAccess/pair/a-none", 1, MC_POINTER_ACCESS_NONE);
    set(a, "cuMemPoolSetAccess/pair/a-rw-again", 1, MC_POINTER_ACCESS_READWRITE);

    PARITY_CHECK(mc_free_async(ctx1, pb, s1) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx1, s1) == MC_OK);
    PARITY_SECTION("cuMemPoolDestroy/pair/b-first") {
        PARITY_CHECK(mc_mem_pool_destroy(b) == MC_OK);
    }

    PARITY_CHECK(mc_free_async(ctx0, pa, s0) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    PARITY_SECTION("cuMemPoolDestroy/pair/a-last") {
        PARITY_CHECK(mc_mem_pool_destroy(a) == MC_OK);
    }

    PARITY_CHECK(mc_fini(ctx1) == MC_OK);
    PARITY_CHECK(mc_fini(ctx0) == MC_OK);
    return 0;
}
