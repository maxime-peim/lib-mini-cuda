/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_range.mc.c — libmc's twin of mem_range.c: the same sections, made with
 * libmc's nearest calls, so `parity diff memory/mem_range` compares them.
 *
 *   cuMemGetAddressRange  ->  mc_mem_get_address_range
 *   cuMemAlloc            ->  mc_malloc_device(ctx, n)
 *   cuMemAllocHost        ->  mc_malloc_host(ctx, n)
 *   cuMemHostRegister     ->  mc_host_register(ctx, p, n, 0)
 *   cuMemAllocManaged     ->  mc_malloc_managed
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define KIB(n) ((size_t)(n) << 10)
#define MIB(n) ((size_t)(n) << 20)

static mc_ctx_t *ctx;

static void query(const char *what, const void *ptr) {
    char label[96];
    void *base = (void *)0x5e5e; /* a sentinel: does a refusal write the outputs? */
    size_t size = 0x5e5e;
    mc_status_t rc;

    snprintf(label, sizeof(label), "cuMemGetAddressRange/%s", what);
    PARITY_SECTION(label) {
        rc = mc_mem_get_address_range(ctx, ptr, &base, &size);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    /* The base is an address, so it prints as its offset from the queried
     * pointer; a refusal shows whether it left the sentinel or wrote NULL. */
    if (base == (void *)0x5e5e) {
        PARITY_RESULT(label, "base untouched size 0x%zx", size);
    } else if (base == nullptr) {
        PARITY_RESULT(label, "base NULL size 0x%zx", size);
    } else {
        PARITY_RESULT(label, "base %+lld size 0x%zx", (long long)((intptr_t)base - (intptr_t)ptr),
                      size);
    }

    printf("%s -> base %p\n", label, base);
}

int main(void) {
    mc_status_t rc;
    void *dev_ptr;
    void *gone;
    void *host;
    char *registered;
    void *host_odd;
    char *page;
    void *managed;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    PARITY_CHECK(mc_malloc_device(ctx, 1000, &dev_ptr) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, KIB(4), &gone) == MC_OK);
    PARITY_CHECK(dev_ptr != nullptr && gone != nullptr);
    PARITY_CHECK(mc_free(ctx, gone) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, KIB(64), &host) == MC_OK);
    registered = aligned_alloc(KIB(64), KIB(64));
    PARITY_CHECK(host != nullptr && registered != nullptr);
    PARITY_CHECK(mc_host_register(ctx, registered, KIB(64), 0) == MC_OK);
    rc = mc_malloc_managed(ctx, MIB(2), &managed);
    PARITY_CHECK(rc == MC_OK && managed != nullptr);
    PARITY_CHECK(mc_malloc_host(ctx, 1000, &host_odd) == MC_OK);
    page = aligned_alloc(KIB(4), KIB(4));
    PARITY_CHECK(host_odd != nullptr && page != nullptr);
    PARITY_CHECK(mc_host_register(ctx, page + 100, 1000, 0) == MC_OK);
    printf("device %p (1000 B), freed %p, host %p, registered %p, managed %p\n", (void *)dev_ptr,
           gone, (void *)host, (void *)registered, (void *)managed);

    query("device/base", dev_ptr);
    query("device/last-byte", (char *)dev_ptr + 999);
    query("device/past-end", (char *)dev_ptr + 1000);
    query("host/interior", (char *)host + 100);
    query("registered/interior", registered + 100);
    query("managed/interior", (char *)managed + 100);
    query("host-1000B/last-byte", (char *)host_odd + 999);
    query("host-1000B/past-end", (char *)host_odd + 1000);
    query("registered-1000B/base", page + 100);
    query("registered-1000B/before", page + 99);
    query("registered-1000B/past-end", page + 1100);
    query("freed", gone);
    query("unknown", (void *)0x1000);

    PARITY_CHECK(mc_host_unregister(ctx, page + 100) == MC_OK);
    free(page);
    PARITY_CHECK(mc_free(ctx, host_odd) == MC_OK);
    PARITY_CHECK(mc_free(ctx, managed) == MC_OK);
    PARITY_CHECK(mc_host_unregister(ctx, registered) == MC_OK);
    free(registered);
    PARITY_CHECK(mc_free(ctx, host) == MC_OK);
    PARITY_CHECK(mc_free(ctx, dev_ptr) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
