/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * copy.c — the smallest complete program: a context on GPU 0, a device buffer
 * and a pinned host buffer, a round trip through the GPU, checked.
 * mc_init retains device 0's primary context, as a CUDA runtime program's first
 * call does; mc_fini releases it.
 */
#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(call)                                                                                \
    do {                                                                                           \
        mc_status_t s_ = (call);                                                                   \
        if (s_ != MC_OK) {                                                                         \
            fprintf(stderr, "%s: %s\n", #call, mc_status_name(s_));                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

enum { N = 1 << 20 };

int main(void) {
    mc_ctx_t *ctx;
    CHECK(mc_init(&ctx));

    void *dev, *host;
    CHECK(mc_malloc_device(ctx, N * sizeof(uint32_t), &dev));
    CHECK(mc_malloc_host(ctx, N * sizeof(uint32_t), &host));
    uint32_t *h = host;
    for (uint32_t i = 0; i < N; i++)
        h[i] = i * 2654435761u;

    CHECK(mc_memcpy(ctx, dev, host, N * sizeof(uint32_t))); /* host to device */
    memset(host, 0, N * sizeof(uint32_t));
    CHECK(mc_memcpy(ctx, host, dev, N * sizeof(uint32_t))); /* and back */

    for (uint32_t i = 0; i < N; i++) {
        if (h[i] != i * 2654435761u) {
            fprintf(stderr, "word %u: %#x\n", i, h[i]);
            return 1;
        }
    }
    CHECK(mc_free(ctx, host));
    CHECK(mc_free(ctx, dev));
    CHECK(mc_fini(ctx));
    printf("PASS\n");
    return 0;
}
