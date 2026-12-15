/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * ctx_reuse.mc.c — ctx_reuse.c against libmc.
 *
 *   cuDevicePrimaryCtxRetain/Release  ->  mc_device_primary_ctx_retain/release
 *   cuCtxCreate / cuCtxDestroy        ->  mc_init_ex / mc_fini
 *   cuMemAlloc                        ->  mc_malloc_device
 *   cuMemAllocHost                    ->  mc_malloc_host
 *   cuMemGetAddressRange              ->  mc_mem_get_address_range
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>

#define MIB(n) ((size_t)(n) << 20)

static void cycle(const char *tag, void **out_dev) {
    char label[64];
    mc_ctx_t *c = nullptr;
    void *d = nullptr;
    void *h = nullptr;

    snprintf(label, sizeof(label), "create/%s", tag);
    PARITY_SECTION(label) {
        PARITY_CHECK(parity_mc_init(&c) == MC_OK);
    }

    snprintf(label, sizeof(label), "alloc/%s", tag);
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_malloc_device(c, MIB(1), &d) == MC_OK);
    }

    PARITY_RESULT(label, "%p", d);
    snprintf(label, sizeof(label), "host/%s", tag);
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_malloc_host(c, 4096, &h) == MC_OK);
    }

    PARITY_RESULT(label, "%p", h);
    snprintf(label, sizeof(label), "destroy/%s", tag);
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_fini(c) == MC_OK);
    }

    *out_dev = d;
}

int main(void) {
    mc_ctx_t *primary = nullptr;
    void *d;
    void *first = nullptr;
    char tag[16];

    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_retain(&primary, 0) == MC_OK);

    for (int i = 1; i <= 3; i++) {
        snprintf(tag, sizeof(tag), "%d", i);
        cycle(tag, &d);
        if (i == 1) {
            first = d;
        }
    }

    for (int i = 0; i < 64; i++) {
        mc_ctx_t *c = nullptr;

        PARITY_CHECK(parity_mc_init(&c) == MC_OK);
        PARITY_CHECK(mc_fini(c) == MC_OK);
    }

    cycle("after-64", &d);

    /* stale/: context 1's device pointer, asked of the primary context. */
    PARITY_SECTION("stale/get-range") {
        void *base = nullptr;
        size_t size = 0;
        mc_status_t rc = mc_mem_get_address_range(primary, first, &base, &size);

        PARITY_RESULT("stale/get-range", "%s", parity_mc_status(rc));
    }

    PARITY_CHECK(mc_device_primary_ctx_release(0) == MC_OK);
    return 0;
}
