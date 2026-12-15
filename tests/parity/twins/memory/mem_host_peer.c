/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_host_peer.mc.c — mem_host_peer.c against libmc: pinned host memory with
 * a second GPU's context alive.
 *
 *   cuDevicePrimaryCtxRetain / Release  ->  mc_init_ex (device 1) / mc_fini
 *   cuMemAllocHost                      ->  mc_malloc_host(ctx, n)
 *   cuMemHostAlloc WRITECOMBINED        ->  mc_malloc_host_wc
 *   cuMemHostRegister / Unregister      ->  mc_host_register / mc_host_unregister
 *   cuMemFreeHost                       ->  mc_free
 *
 * Needs two GPUs visible; the allocations are made in ordinal 0's context.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <stdlib.h>

#define KIB(n) ((size_t)(n) << 10)
#define MIB(n) ((size_t)(n) << 20)

static mc_ctx_t *ctx0;

static void *alloc(const char *label, size_t n) {
    void *p = nullptr;
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_malloc_host(ctx0, n, &p);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    return p;
}

static void release(const char *label, void *p) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_free(ctx0, p);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

int main(void) {
    mc_init_params_t on1 = {
        .size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES, .device = 1};
    mc_ctx_t *ctx1;
    void *small;
    void *both;
    void *after;
    int n = 0;

    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&n) == MC_OK);
    PARITY_CHECK(n >= 2);
    PARITY_CHECK(parity_mc_init(&ctx0) == MC_OK);

    small = alloc("cuMemAllocHost/one-ctx", KIB(4));
    PARITY_SECTION("cuDevicePrimaryCtxRetain/second") {
        PARITY_CHECK(mc_init_ex(&ctx1, &on1) == MC_OK);
    }

    both = alloc("cuMemAllocHost/two-ctx/64MiB", MIB(64));
    release("cuMemFreeHost/two-ctx/64MiB", both);
    {
        void *wc = nullptr;
        void *page = aligned_alloc(4096, 4096);
        mc_status_t rc;

        PARITY_CHECK(page != nullptr);
        PARITY_SECTION("cuMemHostAlloc/two-ctx/wc") {
            rc = mc_malloc_host_wc(ctx0, MIB(2), &wc);
        }

        PARITY_RESULT("cuMemHostAlloc/two-ctx/wc", "%s", parity_mc_status(rc));
        release("cuMemFreeHost/two-ctx/wc", wc);
        PARITY_SECTION("cuMemHostRegister/two-ctx") {
            rc = mc_host_register(ctx0, page, 4096, 0);
        }

        PARITY_RESULT("cuMemHostRegister/two-ctx", "%s", parity_mc_status(rc));
        PARITY_SECTION("cuMemHostUnregister/two-ctx") {
            rc = mc_host_unregister(ctx0, page);
        }

        PARITY_RESULT("cuMemHostUnregister/two-ctx", "%s", parity_mc_status(rc));
        free(page);
    }

    PARITY_SECTION("cuDevicePrimaryCtxRelease/second") {
        PARITY_CHECK(mc_fini(ctx1) == MC_OK);
    }

    after = alloc("cuMemAllocHost/after-release/64MiB", MIB(64));
    release("cuMemFreeHost/after-release/64MiB", after);
    release("cuMemFreeHost/one-ctx", small);
    PARITY_CHECK(mc_fini(ctx0) == MC_OK);
    return 0;
}
