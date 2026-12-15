/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_alloc_table_test — the allocation table grows past any fixed size, reuses
 * freed slots, and finds a pointer inside an allocation as well as the exact
 * pointer.  No GPU: the table is driven directly, with fake buffer addresses.
 */

#include "context/context.h"
#include "gpu/process.h"
#include "memory/alloc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define EXPECT(cond, msg)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                                   \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define COUNT 1000
#define BUF_SIZE 4096ULL

static void *buf_at(int i) {
    return (void *)(uintptr_t)(0x100000000ULL + (uintptr_t)i * 0x10000ULL);
}

int main(void) {
    mc__process_ready(); /* the contexts below are built by hand */
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    NvU64 off = 99;
    int i;

    EXPECT(ctx != nullptr, "calloc ctx");
    if (ctx == nullptr) {
        return 1;
    }

    /* Insert well past the old 256-slot limit; each slot is filled before the
     * next insert, as the allocators do. */
    for (i = 0; i < COUNT; i++) {
        mc_alloc_t *slot = mc__alloc_table_insert(ctx);
        EXPECT(slot != nullptr, "insert grows the table");
        if (slot == nullptr) {
            break;
        }

        slot->ptr = buf_at(i);
        slot->size = BUF_SIZE;
        slot->gpu_va = (NvU64)(uintptr_t)buf_at(i);
    }

    EXPECT(ctx->alloc_len == COUNT, "every insert claimed a slot");

    /* Exact lookup and interior lookup both find the owning slot. */
    for (i = 0; i < COUNT; i++) {
        mc_alloc_t *exact = mc__alloc_table_lookup(ctx, buf_at(i));
        EXPECT(exact != nullptr && exact->ptr == buf_at(i), "exact lookup");
        mc_alloc_t *inner = mc__alloc_table_find(ctx, (char *)buf_at(i) + 100, &off);
        EXPECT(inner == exact, "interior find returns the owning slot");
        EXPECT(off == 100, "interior find reports the offset");
    }

    /* One byte past the end belongs to no allocation. */
    EXPECT(mc__alloc_table_find(ctx, (char *)buf_at(0) + BUF_SIZE, &off) == nullptr,
           "end of allocation is outside it");

    /* Freeing a slot clears it, and the next insert reuses that slot. */
    {
        mc_alloc_t *freed = mc__alloc_table_lookup(ctx, buf_at(7));
        memset(freed, 0, sizeof(*freed));
        EXPECT(mc__alloc_table_lookup(ctx, buf_at(7)) == nullptr, "freed slot no longer found");
        EXPECT(mc__alloc_table_insert(ctx) == freed, "insert reuses the freed slot");
        EXPECT(ctx->alloc_len == COUNT, "reuse does not grow the table");
    }

    /* The address range is what was asked for, not the page behind it, as
     * cuMemGetAddressRange answers for a 1000-byte pinned allocation. */
    {
        mc_alloc_t *host = mc__alloc_table_lookup(ctx, buf_at(9));
        void *base = (void *)1;
        size_t size = 1;

        host->requested = 1000;
        EXPECT(mc_mem_get_address_range(ctx, (char *)buf_at(9) + 999, &base, &size) == MC_OK &&
                   base == buf_at(9) && size == 1000,
               "the last requested byte resolves to base and requested size");
        EXPECT(mc_mem_get_address_range(ctx, (char *)buf_at(9) + 1000, &base, &size) ==
                       MC_ENOTFOUND &&
                   base == nullptr && size == 0,
               "past the requested size is refused, with zeroed outputs");
        EXPECT(mc_mem_get_address_range(ctx, buf_at(9), nullptr, &size) == MC_OK && size == 1000,
               "the base output may be NULL");
        EXPECT(mc_mem_get_address_range(ctx, (void *)0x1000, &base, nullptr) == MC_ENOTFOUND,
               "an unknown pointer is refused");
        EXPECT(mc_mem_get_address_range(nullptr, buf_at(9), &base, &size) == MC_ECONTEXT,
               "no context is CUDA_ERROR_INVALID_CONTEXT");
        EXPECT(mc_malloc_device(nullptr, 4096, &base) == MC_ECONTEXT,
               "an allocation with no context is CUDA_ERROR_INVALID_CONTEXT");
    }

    free(ctx->allocs);
    free(ctx);

    if (failures == 0) {
        printf("mc_alloc_table_test: ok\n");
    }

    return failures == 0 ? 0 : 1;
}
