/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_host.mc.c — libmc's twin of mem_host.c:
 *
 *   cuMemAllocHost       ->  mc_malloc_host(ctx, n)
 *   cuMemHostAlloc       ->  mc_malloc_host, or mc_malloc_host_wc for
 *                            WRITECOMBINED.  libmc has no PORTABLE memory, so
 *                            PORTABLE gets the default allocation, and every
 *                            block is mapped, as DEVICEMAP asks.
 *   cuMemHostGetDevicePointer -> mc_gpu_va
 *   cuMemHostGetFlags    ->  mc_host_get_flags
 *   cuMemHostRegister    ->  mc_host_register
 *   cuMemHostUnregister  ->  mc_host_unregister
 *   cuMemFreeHost        ->  mc_free
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define KIB(n) ((size_t)(n) << 10)
#define MIB(n) ((size_t)(n) << 20)

static const struct {
    const char *name;
    size_t bytes;
} sizes[] = {
    {"4KiB", KIB(4)},
    {"2MiB", MIB(2)},
    {"64MiB", MIB(64)},
};

static const struct {
    const char *name;
    bool wc;
} flagsets[] = {
    {"default", false},
    {"portable", false},
    {"devicemap", false},
    {"writecombined", true},
};

/* A failed mc_malloc_* returns a status and a NULL pointer; the status names the failure. */
static void report_ptr(const char *label, mc_status_t rc, const void *p) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(p != nullptr);
}

static void report_mc(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
}

/* For a call that may fail on purpose: the result is printed as it is. */
static void result_mc(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static void report_free(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static void report_gpu_va(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
}

static const char *same_address(uint64_t d, const void *host) {
    return d == (uint64_t)(uintptr_t)host ? "the host address" : "distinct";
}

static mc_status_t host_alloc(mc_ctx_t *ctx, size_t n, bool wc, void **out) {
    return wc ? mc_malloc_host_wc(ctx, n, out) : mc_malloc_host(ctx, n, out);
}

int main(void) {
    mc_ctx_t *ctx;
    void *p4k_first = nullptr;
    void *p4k_second = nullptr;
    void *big[sizeof(sizes) / sizeof(sizes[0])];
    void *mapped[sizeof(flagsets) / sizeof(flagsets[0])];
    void *reg_buf;
    mc_status_t rc;
    uint64_t dptr = 0;
    unsigned flags = 0;
    char label[96];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    PARITY_SECTION("cuMemAllocHost/4KiB/first") {
        rc = mc_malloc_host(ctx, KIB(4), &p4k_first);
    }

    report_ptr("cuMemAllocHost/4KiB/first", rc, p4k_first);
    PARITY_SECTION("cuMemAllocHost/4KiB/second") {
        rc = mc_malloc_host(ctx, KIB(4), &p4k_second);
    }

    report_ptr("cuMemAllocHost/4KiB/second", rc, p4k_second);
    PARITY_RESULT("cuMemAllocHost/4KiB/second/placement", "%s",
                  p4k_second == p4k_first ? "same" : "distinct");
    printf("cuMemAllocHost/4KiB -> %p, %p\n", p4k_first, p4k_second);

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        snprintf(label, sizeof(label), "cuMemAllocHost/%s", sizes[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_host(ctx, sizes[i].bytes, &big[i]);
        }

        report_ptr(label, rc, big[i]);
        printf("%s -> %p\n", label, big[i]);
    }

    for (size_t i = 0; i < sizeof(flagsets) / sizeof(flagsets[0]); i++) {
        snprintf(label, sizeof(label), "cuMemHostAlloc/%s", flagsets[i].name);
        PARITY_SECTION(label) {
            rc = host_alloc(ctx, KIB(64), flagsets[i].wc, &mapped[i]);
        }

        report_ptr(label, rc, mapped[i]);
        printf("%s -> %p\n", label, mapped[i]);
    }

    {
        void *again = nullptr;
        mc_status_t freed = MC_OK; /* unset when the allocation fails, which exits first */

        PARITY_SECTION("cuMemHostAlloc/devicemap/second") {
            rc = mc_malloc_host(ctx, KIB(64), &again);
            if (again != nullptr) {
                freed = mc_free(ctx, again);
            }
        }

        report_ptr("cuMemHostAlloc/devicemap/second", rc, again);
        report_free("cuMemFreeHost/devicemap/second", freed);
    }

    PARITY_SECTION("cuMemHostGetDevicePointer/devicemap") {
        rc = mc_gpu_va(ctx, mapped[2], 0, &dptr);
    }

    report_gpu_va("cuMemHostGetDevicePointer/devicemap", rc);
    PARITY_RESULT("cuMemHostGetDevicePointer/devicemap/address", "%s",
                  same_address(dptr, mapped[2]));
    printf("cuMemHostGetDevicePointer -> 0x%llx (host 0x%llx)\n", (unsigned long long)dptr,
           (unsigned long long)(uintptr_t)mapped[2]);
    PARITY_SECTION("cuMemHostGetFlags/devicemap") {
        rc = mc_host_get_flags(ctx, mapped[2], &flags);
    }

    report_mc("cuMemHostGetFlags/devicemap", rc);
    PARITY_RESULT("cuMemHostGetFlags/devicemap/flags", "0x%x", flags);
    printf("cuMemHostGetFlags/devicemap -> 0x%x\n", flags);
    PARITY_SECTION("cuMemHostGetFlags/default") {
        rc = mc_host_get_flags(ctx, mapped[0], &flags);
    }

    report_mc("cuMemHostGetFlags/default", rc);
    PARITY_RESULT("cuMemHostGetFlags/default/flags", "0x%x", flags);
    printf("cuMemHostGetFlags/default -> 0x%x\n", flags);
    for (size_t i = 0; i < sizeof(flagsets) / sizeof(flagsets[0]); i++) {
        rc = mc_host_get_flags(ctx, mapped[i], &flags);
        snprintf(label, sizeof(label), "cuMemHostGetFlags/%s", flagsets[i].name);
        PARITY_RESULT(label, "%s flags 0x%x", parity_mc_status(rc), flags);
        PARITY_CHECK(rc == MC_OK);
        printf("cuMemHostGetFlags/%s -> 0x%x\n", flagsets[i].name, flags);
    }

    reg_buf = aligned_alloc(4096, KIB(64));
    PARITY_CHECK(reg_buf != nullptr);
    PARITY_SECTION("cuMemHostRegister/64KiB/devicemap") {
        rc = mc_host_register(ctx, reg_buf, KIB(64), MC_HOST_REGISTER_DEVICEMAP);
    }

    report_mc("cuMemHostRegister/64KiB/devicemap", rc);
    PARITY_SECTION("cuMemHostGetDevicePointer/registered") {
        rc = mc_gpu_va(ctx, reg_buf, 0, &dptr);
    }

    report_gpu_va("cuMemHostGetDevicePointer/registered", rc);
    PARITY_RESULT("cuMemHostGetDevicePointer/registered/address", "%s",
                  same_address(dptr, reg_buf));
    printf("registered device pointer -> 0x%llx\n", (unsigned long long)dptr);
    PARITY_SECTION("cuMemHostUnregister/64KiB") {
        rc = mc_host_unregister(ctx, reg_buf);
    }

    report_mc("cuMemHostUnregister/64KiB", rc);
    free(reg_buf);

    reg_buf = aligned_alloc(4096, KIB(16));
    PARITY_CHECK(reg_buf != nullptr);
    PARITY_SECTION("cuMemHostRegister/unaligned/3pages") {
        rc = mc_host_register(ctx, (char *)reg_buf + 100, 8192, 0);
    }

    result_mc("cuMemHostRegister/unaligned/3pages", rc);
    PARITY_SECTION("cuMemHostRegister/shared-page") {
        rc = mc_host_register(ctx, (char *)reg_buf + 100 + 8192, 1000, 0);
    }

    result_mc("cuMemHostRegister/shared-page", rc);
    PARITY_SECTION("cuMemHostUnregister/unaligned/3pages") {
        rc = mc_host_unregister(ctx, (char *)reg_buf + 100);
    }

    report_mc("cuMemHostUnregister/unaligned/3pages", rc);
    if (rc == MC_OK) {
        PARITY_SECTION("cuMemHostUnregister/shared-page") {
            rc = mc_host_unregister(ctx, (char *)reg_buf + 100 + 8192);
        }

        report_mc("cuMemHostUnregister/shared-page", rc);
    }

    free(reg_buf);

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        snprintf(label, sizeof(label), "cuMemFreeHost/%s", sizes[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, big[i]);
        }

        report_free(label, rc);
    }

    for (size_t i = 0; i < sizeof(flagsets) / sizeof(flagsets[0]); i++) {
        snprintf(label, sizeof(label), "cuMemFreeHost/64KiB/%s", flagsets[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, mapped[i]);
        }

        report_free(label, rc);
    }

    PARITY_SECTION("cuMemFreeHost/4KiB/second") {
        rc = mc_free(ctx, p4k_second);
    }

    report_free("cuMemFreeHost/4KiB/second", rc);
    PARITY_SECTION("cuMemFreeHost/4KiB/first") {
        rc = mc_free(ctx, p4k_first);
    }

    report_free("cuMemFreeHost/4KiB/first", rc);

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
