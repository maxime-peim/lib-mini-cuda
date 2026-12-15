/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_managed_block.mc.c — libmc's twin of mem_managed_block.c: the same
 * sections, made with libmc's nearest calls.
 *
 *   cuMemAllocManaged(GLOBAL or HOST)  ->  mc_malloc_managed(ctx, n)
 *   cuMemFree                          ->  mc_free
 *   cuMemGetAddressRange               ->  mc_mem_get_address_range
 *
 * libmc has no attach flag: CU_MEM_ATTACH_HOST made no call of its own.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>

#define KIB(n) ((size_t)(n) << 10)
#define MIB(n) ((size_t)(n) << 20)

#define FILL 256 /* 2 MiB allocations in a 512 MiB window */

static const struct {
    const char *name;
    size_t bytes;
} sizes[] = {
    {"1B", 1},
    {"4KiB", KIB(4)},
    {"4KiB+1", KIB(4) + 1},
    {"64KiB", KIB(64)},
    {"1MiB+4KiB", MIB(1) + KIB(4)},
    {"2MiB+4KiB", MIB(2) + KIB(4)},
    {"64MiB", MIB(64)},
};

#define NSIZES (sizeof(sizes) / sizeof(sizes[0]))

/* A failed mc_malloc_* returns a status and a NULL pointer; the status names the failure. */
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

/* The /proc/self/maps line that holds `p`.  The result is the mapping's span,
 * or that none holds it; the lines themselves are free-form. */
static void show_mapping(const char *what, void *ptr) {
    uintptr_t p = (uintptr_t)ptr;
    char line[512];
    FILE *maps = fopen("/proc/self/maps", "r");
    unsigned long long span = 0;

    while (maps != nullptr && fgets(line, sizeof(line), maps) != nullptr) {
        unsigned long long lo;
        unsigned long long hi;
        if (sscanf(line, "%llx-%llx", &lo, &hi) == 2 && lo <= p && p < hi) {
            printf("%s -> %s", what, line);
            span = hi - lo;
        }
    }

    if (maps != nullptr) {
        fclose(maps);
    }

    if (span != 0) {
        PARITY_RESULT(what, "mapped span 0x%llx", span);
    } else {
        PARITY_RESULT(what, "not mapped");
    }
}

static long long diff(const void *a, const void *b) {
    return (long long)((uintptr_t)a - (uintptr_t)b);
}

int main(void) {
    mc_status_t rc;
    mc_ctx_t *ctx;
    void *ptr[NSIZES][2] = {{nullptr}};
    static void *fill[FILL + 1];
    void *hole = nullptr;
    void *attach_host = nullptr;
    char label[96];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    for (size_t i = 0; i < NSIZES; i++) {
        for (int k = 0; k < 2; k++) {
            void *base = nullptr;
            size_t range = 0;
            snprintf(label, sizeof(label), "cuMemAllocManaged/%s/%s", sizes[i].name,
                     k == 0 ? "first" : "second");
            PARITY_SECTION(label) {
                rc = mc_malloc_managed(ctx, sizes[i].bytes, &ptr[i][k]);
            }

            report_ptr(label, rc, ptr[i][k]);
            if (k == 1) {
                snprintf(label, sizeof(label), "cuMemAllocManaged/%s/second/offset", sizes[i].name);
                PARITY_RESULT(label, "%lld", diff(ptr[i][1], ptr[i][0]));
            }

            mc_status_t rc = mc_mem_get_address_range(ctx, ptr[i][k], &base, &range);
            snprintf(label, sizeof(label), "cuMemAllocManaged/%s/%s/range", sizes[i].name,
                     k == 0 ? "first" : "second");
            PARITY_RESULT(label, "%s base %s size %zu", parity_mc_status(rc),
                          base == ptr[i][k] ? "the pointer" : "other", range);
            PARITY_CHECK(rc == MC_OK);
            printf("%s -> 0x%llx range 0x%llx+0x%zx\n", label,
                   (unsigned long long)(uintptr_t)ptr[i][k], (unsigned long long)(uintptr_t)base,
                   range);
            snprintf(label, sizeof(label), "cuMemAllocManaged/%s/%s/mapping", sizes[i].name,
                     k == 0 ? "first" : "second");
            show_mapping(label, ptr[i][k]);
        }
    }

    /* A freed slot: is it reused? */
    PARITY_SECTION("cuMemFree/managed/4KiB/first") {
        rc = mc_free(ctx, ptr[1][0]);
    }

    report_free("cuMemFree/managed/4KiB/first", rc);
    PARITY_SECTION("cuMemAllocManaged/4KiB/hole") {
        rc = mc_malloc_managed(ctx, KIB(4), &hole);
    }

    report_ptr("cuMemAllocManaged/4KiB/hole", rc, hole);
    PARITY_RESULT("cuMemAllocManaged/4KiB/hole/placement", "%s",
                  hole == ptr[1][0] ? "reused" : "distinct");
    printf("hole -> 0x%llx (freed 0x%llx)\n", (unsigned long long)(uintptr_t)hole,
           (unsigned long long)(uintptr_t)ptr[1][0]);
    ptr[1][0] = hole;

    PARITY_SECTION("cuMemAllocManaged/attach-host") {
        rc = mc_malloc_managed(ctx, KIB(64), &attach_host);
    }

    report_ptr("cuMemAllocManaged/attach-host", rc, attach_host);
    printf("attach-host -> 0x%llx\n", (unsigned long long)(uintptr_t)attach_host);
    PARITY_SECTION("cuMemFree/managed/attach-host") {
        rc = mc_free(ctx, attach_host);
    }

    report_free("cuMemFree/managed/attach-host", rc);

    for (size_t i = 0; i < NSIZES; i++) {
        for (int k = 0; k < 2; k++) {
            snprintf(label, sizeof(label), "cuMemFree/managed/%s/%s", sizes[i].name,
                     k == 0 ? "first" : "second");
            PARITY_SECTION(label) {
                rc = mc_free(ctx, ptr[i][k]);
            }

            report_free(label, rc);
        }
    }

    {
        void *src;
        void *dst;
        void *dev_buf;
        int same = 1;

        rc = mc_malloc_managed(ctx, MIB(1), &src);
        PARITY_CHECK(rc == MC_OK && src != nullptr);
        rc = mc_malloc_managed(ctx, MIB(1), &dst);
        PARITY_CHECK(rc == MC_OK && dst != nullptr);
        rc = mc_malloc_device(ctx, MIB(1), &dev_buf);
        PARITY_CHECK(rc == MC_OK && dev_buf != nullptr);
        for (size_t i = 0; i < MIB(1); i++) {
            ((unsigned char *)src)[i] = (unsigned char)(i * 7);
            ((unsigned char *)dst)[i] = 0;
        }

        PARITY_SECTION("cuMemcpy/managed-to-device") {
            rc = mc_memcpy(ctx, dev_buf, src, MIB(1));
        }

        report_mc("cuMemcpy/managed-to-device", rc);
        PARITY_SECTION("cuMemcpy/device-to-managed") {
            rc = mc_memcpy(ctx, dst, dev_buf, MIB(1));
        }

        report_mc("cuMemcpy/device-to-managed", rc);
        for (size_t i = 0; i < MIB(1); i++) {
            same &= ((unsigned char *)dst)[i] == (unsigned char)(i * 7);
        }

        PARITY_RESULT("cuMemcpy/managed/round-trip", "%s", same ? "match" : "MISMATCH");
        printf("managed copy round trip -> %s\n", same ? "match" : "MISMATCH");
        PARITY_CHECK(mc_free(ctx, dev_buf) == MC_OK);
        PARITY_CHECK(mc_free(ctx, dst) == MC_OK);
        PARITY_CHECK(mc_free(ctx, src) == MC_OK);
    }

    for (int i = 0; i <= FILL; i++) {
        if (i == 0 || i >= FILL - 1) {
            snprintf(label, sizeof(label), "cuMemAllocManaged/2MiB/fill/%d", i);
            PARITY_SECTION(label) {
                rc = mc_malloc_managed(ctx, MIB(2), &fill[i]);
            }

            report_ptr(label, rc, fill[i]);
        } else {
            rc = mc_malloc_managed(ctx, MIB(2), &fill[i]);
            PARITY_CHECK(rc == MC_OK && fill[i] != nullptr);
        }
    }

    PARITY_RESULT("cuMemAllocManaged/2MiB/fill/next", "%s",
                  (uintptr_t)fill[FILL] != (uintptr_t)fill[FILL - 1] + MIB(2) ? "new window"
                                                                              : "same window");
    printf("fill -> first 0x%llx, last in window 0x%llx, next 0x%llx\n",
           (unsigned long long)(uintptr_t)fill[0], (unsigned long long)(uintptr_t)fill[FILL - 1],
           (unsigned long long)(uintptr_t)fill[FILL]);
    PARITY_SECTION("cuMemFree/managed/2MiB/fill/next") {
        rc = mc_free(ctx, fill[FILL]);
    }

    report_free("cuMemFree/managed/2MiB/fill/next", rc);
    for (int i = 0; i < FILL; i++) {
        if (i == FILL - 1) {
            PARITY_SECTION("cuMemFree/managed/2MiB/fill/last") {
                rc = mc_free(ctx, fill[i]);
            }

            report_free("cuMemFree/managed/2MiB/fill/last", rc);
        } else {
            PARITY_CHECK(mc_free(ctx, fill[i]) == MC_OK);
        }
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
