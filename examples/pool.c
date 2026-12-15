/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * pool.c — stream-ordered allocation, as cuMemAllocAsync: memory is allocated
 * and freed in stream order from the device's default pool, so a free followed
 * by an allocation on the same stream can reuse the memory without waiting.
 */
#include <mc/mc.h>

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

#define CHECK(call)                                                                                \
    do {                                                                                           \
        mc_status_t s_ = (call);                                                                   \
        if (s_ != MC_OK) {                                                                         \
            fprintf(stderr, "%s: %s\n", #call, mc_status_name(s_));                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *stream;
    mc_mem_pool_t *pool;
    CHECK(mc_init(&ctx));
    CHECK(mc_stream_create(ctx, &stream));
    CHECK(mc_device_mem_pool(ctx, &pool));

    void *a, *b;
    CHECK(mc_malloc_async(ctx, 1 << 20, stream, &a));
    CHECK(mc_free_async(ctx, a, stream));
    CHECK(mc_malloc_async(ctx, 1 << 20, stream, &b)); /* may reuse a's memory */

    uint64_t used = 0, reserved = 0;
    CHECK(mc_mem_pool_get_attribute(pool, MC_MEM_POOL_ATTR_USED_MEM_CURRENT, &used));
    CHECK(mc_mem_pool_get_attribute(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT, &reserved));
    printf("in use %" PRIu64 " bytes, pool holds %" PRIu64 " bytes; reused: %s\n", used, reserved,
           a == b ? "yes" : "no");

    CHECK(mc_free_async(ctx, b, stream));
    CHECK(mc_stream_synchronize(ctx, stream)); /* the pool returns what it can spare */
    CHECK(mc_stream_destroy(ctx, stream));
    CHECK(mc_fini(ctx));
    printf("PASS\n");
    return 0;
}
