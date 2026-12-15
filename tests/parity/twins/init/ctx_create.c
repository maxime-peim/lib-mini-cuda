/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * ctx_create.mc.c — libmc's twin of ctx_create.c for the context sections.
 *
 *   cuInit/0     ->  mc_driver_init
 *   cuCtxCreate  ->  mc_init_ex (one context bound to /dev/nvidia0)
 *   cuCtxDestroy ->  mc_fini
 *   cuCtxGetCurrent, SetCurrent, PushCurrent, PopCurrent -> mc_ctx_*_current
 *
 * libmc has no explicit context create that is separate from device bind:
 * mc_init_ex builds the context and the device binding together, so the
 * "second" section makes a second libmc context on the same device.
 *
 * The sections with an empty body are the context calls libmc has no function
 * for yet: the device lookup (cuDeviceGet; libmc takes an ordinal), the context queries (device,
 * flags, API version, id, limits, cache config, shared memory config, stream priority range),
 * cuCtxGetExecAffinity and cuCtxSynchronize.  They run so their labels appear; the card entries
 * (cards/init/cuCtxStack.md, cuCtxProperties.md and the rest) name them as gaps.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>

int main(void) {
    mc_ctx_t *first = nullptr;
    mc_ctx_t *second = nullptr;
    mc_ctx_t *current = nullptr;
    mc_ctx_t *popped = nullptr;
    mc_init_params_t params = {.size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES};

    PARITY_SECTION("cuInit/0") {
        PARITY_CHECK(mc_driver_init(0) == MC_OK);
    }

    PARITY_SECTION("cuDeviceGet/0") {
        /* libmc names the device by ordinal in each call: no lookup. */
    }

    PARITY_SECTION("cuCtxCreate/first") {
        PARITY_CHECK(mc_init_ex(&first, &params) == MC_OK);
    }

    PARITY_SECTION("cuCtxGetCurrent/after_create") {
        PARITY_CHECK(mc_ctx_get_current(&current) == MC_OK);
    }

    PARITY_CHECK(current == first);

    PARITY_SECTION("cuCtxCreate/second") {
        PARITY_CHECK(mc_init_ex(&second, &params) == MC_OK);
    }

    printf("cuCtxCreate/first -> %p\ncuCtxCreate/second -> %p\n", (void *)first, (void *)second);

    PARITY_SECTION("cuCtxSetCurrent/first") {
        PARITY_CHECK(mc_ctx_set_current(first) == MC_OK);
    }

    PARITY_SECTION("cuCtxPushCurrent/second") {
        PARITY_CHECK(mc_ctx_push_current(second) == MC_OK);
    }

    PARITY_SECTION("cuCtxPopCurrent/second") {
        PARITY_CHECK(mc_ctx_pop_current(&popped) == MC_OK);
    }

    PARITY_CHECK(popped == second);

    PARITY_SECTION("cuCtxGetDevice/first") {
        /* libmc has no context device query. */
    }

    PARITY_SECTION("cuCtxGetDevice/second") {
        /* libmc has no context device query. */
    }

    PARITY_SECTION("cuCtxGetFlags/first") {
        /* libmc has no context flags query. */
    }

    PARITY_SECTION("cuCtxGetApiVersion/first") {
        /* libmc has no context API version query. */
    }

    PARITY_SECTION("cuCtxGetId/first") {
        /* libmc has no context id. */
    }

    PARITY_SECTION("cuCtxGetId/second") {
        /* libmc has no context id. */
    }

    PARITY_SECTION("cuCtxGetLimit/stack/first") {
        /* libmc has no context limits. */
    }

    PARITY_SECTION("cuCtxGetLimit/stack/second") {
        /* libmc has no context limits. */
    }

    PARITY_SECTION("cuCtxSetLimit/stack") {
        /* libmc has no context limits. */
    }

    PARITY_SECTION("cuCtxGetLimit/stack/after_set") {
        /* libmc has no context limits. */
    }

    PARITY_SECTION("cuCtxGetCacheConfig/first") {
        /* libmc has no context cache config. */
    }

    PARITY_SECTION("cuCtxSetCacheConfig/prefer_shared") {
        /* libmc has no context cache config. */
    }

    PARITY_SECTION("cuCtxGetCacheConfig/after_set") {
        /* libmc has no context cache config. */
    }

    PARITY_SECTION("cuCtxGetSharedMemConfig/first") {
        /* libmc has no shared memory config. */
    }

    PARITY_SECTION("cuCtxGetStreamPriorityRange/first") {
        /* libmc has no stream priority range query. */
    }

    PARITY_SECTION("cuCtxGetStreamPriorityRange/second") {
        /* libmc has no stream priority range query. */
    }

    PARITY_SECTION("cuCtxGetExecAffinity/sm") {
        /* libmc has no execution affinity. */
    }

    PARITY_SECTION("cuCtxSynchronize/first") {
        /* libmc has no context synchronize; mc_stream_synchronize is per stream. */
    }

    PARITY_SECTION("cuCtxPopCurrent/first") {
        PARITY_CHECK(mc_ctx_pop_current(&popped) == MC_OK);
    }

    PARITY_SECTION("cuCtxDestroy/second") {
        PARITY_CHECK(mc_fini(second) == MC_OK);
    }

    PARITY_SECTION("cuCtxDestroy/first") {
        PARITY_CHECK(mc_fini(first) == MC_OK);
    }

    PARITY_SECTION("cuCtxDestroy/null") {
        mc_status_t rc = mc_fini(nullptr);

        PARITY_RESULT("cuCtxDestroy/null", "%s", parity_mc_status(rc));
    }

    return 0;
}
