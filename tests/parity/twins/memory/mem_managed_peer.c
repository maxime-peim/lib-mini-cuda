/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_managed_peer.c — libmc's twin of research's memory/mem_managed_peer: the
 * peer access a managed allocation holds between two GPUs, section for section.
 *
 *   cuDevicePrimaryCtxRetain / Release  ->  mc_device_primary_ctx_retain / release
 *   cuMemAllocManaged                   ->  mc_malloc_managed
 *   cuMemFree                           ->  mc_free
 *   cuMemPoolCreate / Destroy           ->  mc_mem_pool_create / destroy
 *   cuMemPoolSetAccess                  ->  mc_mem_pool_set_access
 *   cuCtxSetCurrent                     ->  none: libmc takes the context in each call
 *
 * Needs two GPUs visible.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>

#define MIB(n) ((size_t)(n) << 20)
#define KIB(n) ((size_t)(n) << 10)

static void *alloc(mc_ctx_t *ctx, const char *label, size_t n) {
    void *p = nullptr;
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_malloc_managed(ctx, n, &p);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
    return p;
}

static void release(mc_ctx_t *ctx, const char *label, void *p) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_free(ctx, p);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
}

int main(void) {
    mc_ctx_t *ctx0;
    mc_ctx_t *ctx1;
    void *a;
    void *b;
    mc_status_t rc;
    int n = 0;

    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&n) == MC_OK);
    PARITY_CHECK(n >= 2);
    PARITY_CHECK(mc_device_primary_ctx_retain(&ctx0, 0) == MC_OK);

    a = alloc(ctx0, "cuMemAllocManaged/one-ctx", MIB(2));
    PARITY_SECTION("cuDevicePrimaryCtxRetain/peer/while-managed") {
        rc = mc_device_primary_ctx_retain(&ctx1, 1);
    }

    PARITY_RESULT("cuDevicePrimaryCtxRetain/peer/while-managed", "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
    PARITY_SECTION("cuDevicePrimaryCtxRelease/peer/while-managed") {
        rc = mc_device_primary_ctx_release(1);
    }

    PARITY_RESULT("cuDevicePrimaryCtxRelease/peer/while-managed", "%s", parity_mc_status(rc));
    release(ctx0, "cuMemFree/one-ctx", a);

    PARITY_CHECK(mc_device_primary_ctx_retain(&ctx1, 1) == MC_OK);

    a = alloc(ctx0, "cuMemAllocManaged/peer/first", MIB(2));
    b = alloc(ctx0, "cuMemAllocManaged/peer/second", MIB(2));
    release(ctx0, "cuMemFree/peer/first", a);
    release(ctx0, "cuMemFree/peer/second", b);
    a = alloc(ctx0, "cuMemAllocManaged/peer/again/first", MIB(2));
    b = alloc(ctx0, "cuMemAllocManaged/peer/again/second", MIB(2));
    release(ctx0, "cuMemFree/peer/again/second", b);
    release(ctx0, "cuMemFree/peer/again/first", a);

    a = alloc(ctx0, "cuMemAllocManaged/peer/piece/first", KIB(4));
    b = alloc(ctx0, "cuMemAllocManaged/peer/piece/second", KIB(4));
    release(ctx0, "cuMemFree/peer/piece/second", b);
    release(ctx0, "cuMemFree/peer/piece/first", a);

    a = alloc(ctx1, "cuMemAllocManaged/peer/on-device-1", MIB(2));
    release(ctx1, "cuMemFree/peer/on-device-1", a);

    {
        mc_mem_pool_props_t props = {};
        mc_mem_access_desc_t rw = {.location = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 1},
                                   .flags = MC_POINTER_ACCESS_READWRITE};
        mc_mem_access_desc_t none = rw;
        mc_mem_pool_t *pool;

        none.flags = MC_POINTER_ACCESS_NONE;
        PARITY_CHECK(mc_mem_pool_create(ctx0, &props, &pool) == MC_OK);
        PARITY_SECTION("cuMemPoolSetAccess/peer/grant") {
            rc = mc_mem_pool_set_access(pool, &rw, 1);
        }

        PARITY_RESULT("cuMemPoolSetAccess/peer/grant", "%s", parity_mc_status(rc));
        a = alloc(ctx0, "cuMemAllocManaged/peer/pool-granted", MIB(2));
        release(ctx0, "cuMemFree/peer/pool-granted", a);
        a = alloc(ctx0, "cuMemAllocManaged/peer/before-revoke", MIB(2));
        PARITY_SECTION("cuMemPoolSetAccess/peer/revoke") {
            rc = mc_mem_pool_set_access(pool, &none, 1);
        }

        PARITY_RESULT("cuMemPoolSetAccess/peer/revoke", "%s", parity_mc_status(rc));
        release(ctx0, "cuMemFree/peer/after-revoke", a);
        PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
    }

    PARITY_CHECK(mc_device_primary_ctx_release(1) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_release(0) == MC_OK);
    return 0;
}
