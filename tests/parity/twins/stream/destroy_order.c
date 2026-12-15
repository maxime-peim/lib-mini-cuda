/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * destroy_order.c — libmc's twin of the research probe of the same name, with the
 * same labels and rounds: does NULL-stream work wait for a destroyed blocking
 * stream's pending work?  A blocking stream fills 256 MiB with 1; the NULL stream
 * then writes 2 to the last 64 KiB.  "B after A" when the last dword is 2.
 *
 *   cuMemAlloc                 -> mc_malloc_device
 *   cuStreamCreate(DEFAULT)    -> mc_stream_create (blocking)
 *   cuMemsetD32Async           -> mc_launch_kernel of `fill` (libmc has no memset)
 *   cuStreamDestroy            -> mc_stream_destroy
 *   cuCtxSynchronize           -> mc_stream_synchronize on the NULL stream and the live stream
 *   cuMemcpyDtoH (synchronous) -> mc_memcpy
 *
 * Built only where nvcc builds the `fill` kernel (tests/CMakeLists.txt).
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <kern_cubins.h> /* generated per architecture (tests/CMakeLists.txt) */
#include <stdint.h>
#include <stdio.h>

#define BIG ((size_t)256 << 20)
#define TAIL (64u * 1024u)
#define ROUNDS 3
#define THREADS 256

static mc_ctx_t *ctx;
static mc_module_t *mod;
static mc_function_t *fill;
static uint32_t *scratch;

static void fill_on(mc_stream_t *s, void *p, int value, size_t n) {
    int v = value;
    void *args[] = {&p, &v};

    PARITY_CHECK(mc_launch_kernel(fill, (uint32_t)(n / THREADS), 1, 1, THREADS, 1, 1, 0, s, args) ==
                 MC_OK);
}

static void race(const char *phase, int mode) {
    char label[160];
    void *buf;

    PARITY_CHECK(mc_malloc_device(ctx, BIG, &buf) == MC_OK);
    for (int r = 0; r < ROUNDS; r++) {
        mc_stream_t *a = nullptr;
        char *last = (char *)buf + BIG - TAIL;

        PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
        PARITY_CHECK(mc_stream_create(ctx, &a) == MC_OK);
        snprintf(label, sizeof(label), "race/%s/r%d/A", phase, r);
        PARITY_SECTION(label) {
            fill_on(a, buf, 1, BIG / 4);
        }

        if (mode == 1) {
            snprintf(label, sizeof(label), "race/%s/r%d/destroy", phase, r);
            PARITY_SECTION(label) {
                PARITY_CHECK(mc_stream_destroy(ctx, a) == MC_OK);
            }
        } else if (mode == 2) {
            PARITY_CHECK(mc_stream_synchronize(ctx, a) == MC_OK);
            snprintf(label, sizeof(label), "race/%s/r%d/destroy", phase, r);
            PARITY_SECTION(label) {
                PARITY_CHECK(mc_stream_destroy(ctx, a) == MC_OK);
            }
        }

        snprintf(label, sizeof(label), "race/%s/r%d/B", phase, r);
        PARITY_SECTION(label) {
            fill_on(nullptr, last, 2, TAIL / 4);
        }

        PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
        if (mode == 0) {
            PARITY_CHECK(mc_stream_synchronize(ctx, a) == MC_OK);
        }

        PARITY_CHECK(mc_memcpy(ctx, scratch, last, sizeof(uint32_t)) == MC_OK);
        if (mode == 0) {
            PARITY_CHECK(mc_stream_destroy(ctx, a) == MC_OK);
        }

        snprintf(label, sizeof(label), "race/%s/r%d", phase, r);
        PARITY_RESULT(label, "%s", scratch[0] == 2 ? "B after A" : "B before A");
    }

    PARITY_CHECK(mc_free(ctx, buf) == MC_OK);
}

int main(void) {
    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_module_load_data(ctx, PARITY_CUBIN(ctx, kern), &mod) == MC_OK);
    PARITY_CHECK(mc_module_get_function(mod, "fill", &fill) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, 4096, (void **)&scratch) == MC_OK);

    race("alive", 0);
    race("destroyed", 1);
    race("destroyed_idle", 2);
    race("destroyed_kernel", 1);

    PARITY_CHECK(mc_free(ctx, scratch) == MC_OK);
    PARITY_CHECK(mc_module_unload(mod) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
