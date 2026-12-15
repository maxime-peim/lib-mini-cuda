/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_alloc.mc.c — libmc's twin of mem_alloc.c: the same sections, made with
 * libmc's nearest calls, so `parity diff memory/mem_alloc` compares them.
 *
 *   cuMemAlloc                 ->  mc_malloc_device(ctx, n)
 *   cuMemFree                  ->  mc_free
 *   cuMemGetAddressRange       ->  mc_mem_get_address_range
 *   cuPointerGetAttribute      ->  mc_pointer_get_attribute
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>

/* The allocation sizes measured, smallest first; as in mem_alloc.c. */
static const struct {
    const char *name;
    size_t bytes;
} sizes[] = {
    {"2MiB", 2u << 20},
    {"64MiB", 64u << 20},
    {"1GiB", 1u << 30},
};

/* mc_malloc_device returns a status and a NULL pointer where libcuda's call
 * fails; the status names the failure. */
static void report_ptr(const char *label, mc_status_t rc, const void *p) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(p != nullptr);
}

static void report_mc(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
}

static void report_free(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

int main(void) {
    mc_ctx_t *ctx;
    void *small_first = nullptr;
    void *small_second = nullptr;
    void *large[sizeof(sizes) / sizeof(sizes[0])];
    mc_status_t rc;
    char label[64];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    PARITY_SECTION("cuMemAlloc/4KiB/first") {
        rc = mc_malloc_device(ctx, 4096, &small_first);
    }

    report_ptr("cuMemAlloc/4KiB/first", rc, small_first);
    PARITY_SECTION("cuMemAlloc/4KiB/second") {
        rc = mc_malloc_device(ctx, 4096, &small_second);
    }

    report_ptr("cuMemAlloc/4KiB/second", rc, small_second);
    PARITY_RESULT("cuMemAlloc/4KiB/second/placement", "%s",
                  small_second == small_first ? "same" : "distinct");
    printf("cuMemAlloc/4KiB/first -> %p\n", small_first);
    printf("cuMemAlloc/4KiB/second -> %p\n", small_second);

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        snprintf(label, sizeof(label), "cuMemAlloc/%s", sizes[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_device(ctx, sizes[i].bytes, &large[i]);
        }

        report_ptr(label, rc, large[i]);
        printf("%s -> %p\n", label, large[i]);
    }

    /* Queries on an interior pointer of the 2 MiB allocation. */
    {
        uint32_t type = 0;
        mc_status_t rc;
        PARITY_SECTION("cuPointerGetAttribute/memory-type") {
            rc = mc_pointer_get_attribute(ctx, (char *)large[0] + 100, MC_POINTER_ATTR_MEMORY_TYPE,
                                          &type);
        }

        report_mc("cuPointerGetAttribute/memory-type", rc);
        PARITY_RESULT("cuPointerGetAttribute/memory-type/value", "%s",
                      type == MC_MEMORY_TYPE_DEVICE ? "CU_MEMORYTYPE_DEVICE" : "other");
        PARITY_CHECK(type == MC_MEMORY_TYPE_DEVICE);
    }

    {
        void *base = nullptr;
        size_t range = 0;
        mc_status_t rc;
        PARITY_SECTION("cuMemGetAddressRange/interior") {
            rc = mc_mem_get_address_range(ctx, (char *)large[0] + 100, &base, &range);
        }

        report_mc("cuMemGetAddressRange/interior", rc);
        PARITY_RESULT("cuMemGetAddressRange/interior/range", "%s size %zu",
                      base == large[0] ? "the allocation" : "other", range);
        printf("cuMemGetAddressRange/interior -> base %p size %zu\n", base, range);
    }

    PARITY_SECTION("cuMemFree/4KiB/second") {
        rc = mc_free(ctx, small_second);
    }

    report_free("cuMemFree/4KiB/second", rc);
    PARITY_SECTION("cuMemFree/4KiB/first") {
        rc = mc_free(ctx, small_first);
    }

    report_free("cuMemFree/4KiB/first", rc);
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        snprintf(label, sizeof(label), "cuMemFree/%s", sizes[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, large[i]);
        }

        report_free(label, rc);
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
