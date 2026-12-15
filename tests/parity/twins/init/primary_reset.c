/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * primary_reset.mc.c — libmc's twin of primary_reset.c: what a caller still
 * holding the primary context sees after a reset.
 *
 *   cuDevicePrimaryCtxRetain, Release, Reset, GetState
 *                                    ->  mc_device_primary_ctx_*
 *   cuMemAlloc(&p, 4096)             ->  mc_malloc_device(primary, 4096, &p)
 *
 *   cuCtxSetCurrent, cuCtxGetCurrent  ->  mc_ctx_set_current, mc_ctx_get_current
 *
 * libmc has no context device query, so the cuCtxGetDevice section runs empty (no call,
 * no result); libmc's calls take the context.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>

int main(void) {
    mc_ctx_t *primary = nullptr;
    mc_ctx_t *again = nullptr;
    void *p = nullptr;
    mc_status_t rc = MC_OK;
    unsigned flags = 0;
    mc_ctx_t *current = nullptr;
    int active = 0;

    PARITY_CHECK(mc_driver_init(0) == MC_OK);

    PARITY_SECTION("cuDevicePrimaryCtxRetain/first") {
        PARITY_CHECK(mc_device_primary_ctx_retain(&primary, 0) == MC_OK);
    }

    PARITY_SECTION("cuCtxSetCurrent/primary") {
        PARITY_CHECK(mc_ctx_set_current(primary) == MC_OK);
    }

    PARITY_SECTION("cuDevicePrimaryCtxReset/active") {
        rc = mc_device_primary_ctx_reset(0);
    }

    PARITY_RESULT("cuDevicePrimaryCtxReset/active", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuDevicePrimaryCtxGetState/after-reset") {
        rc = mc_device_primary_ctx_get_state(0, &flags, &active);
    }

    PARITY_RESULT("cuDevicePrimaryCtxGetState/after-reset", "%s flags 0x%x active %d",
                  parity_mc_status(rc), flags, active);

    PARITY_SECTION("cuCtxGetCurrent/after-reset") {
        rc = mc_ctx_get_current(&current);
    }

    PARITY_RESULT("cuCtxGetCurrent/after-reset", "%s %s", parity_mc_status(rc),
                  current == nullptr   ? "null"
                  : current == primary ? "old handle"
                                       : "other");

    PARITY_SECTION("cuCtxGetDevice/after-reset") {
        /* libmc has no context device query. */
    }

    PARITY_SECTION("cuMemAlloc/after-reset") {
        rc = mc_malloc_device(primary, 4096, &p);
    }

    PARITY_RESULT("cuMemAlloc/after-reset", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuDevicePrimaryCtxGetState/after-alloc") {
        rc = mc_device_primary_ctx_get_state(0, &flags, &active);
    }

    PARITY_RESULT("cuDevicePrimaryCtxGetState/after-alloc", "%s flags 0x%x active %d",
                  parity_mc_status(rc), flags, active);

    PARITY_SECTION("cuCtxSetCurrent/old-handle") {
        rc = mc_ctx_set_current(primary);
    }

    PARITY_RESULT("cuCtxSetCurrent/old-handle", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuDevicePrimaryCtxRetain/after-reset") {
        rc = mc_device_primary_ctx_retain(&again, 0);
    }

    PARITY_RESULT("cuDevicePrimaryCtxRetain/after-reset", "%s %s", parity_mc_status(rc),
                  again == primary ? "same handle" : "new handle");

    PARITY_SECTION("cuCtxSetCurrent/again") {
        rc = mc_ctx_set_current(again);
    }

    PARITY_SECTION("cuMemAlloc/after-retain") {
        if (p == nullptr) {
            rc = mc_malloc_device(again, 4096, &p);
        }
    }

    PARITY_RESULT("cuMemAlloc/after-retain", "%s", parity_mc_status(rc));
    if (p != nullptr) {
        PARITY_CHECK(mc_free(again, p) == MC_OK);
    }

    PARITY_SECTION("cuDevicePrimaryCtxRelease/first") {
        rc = mc_device_primary_ctx_release(0);
    }

    PARITY_RESULT("cuDevicePrimaryCtxRelease/first", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuDevicePrimaryCtxGetState/after-first-release") {
        rc = mc_device_primary_ctx_get_state(0, &flags, &active);
    }

    PARITY_RESULT("cuDevicePrimaryCtxGetState/after-first-release", "%s active %d",
                  parity_mc_status(rc), active);

    PARITY_SECTION("cuDevicePrimaryCtxRelease/second") {
        rc = mc_device_primary_ctx_release(0);
    }

    PARITY_RESULT("cuDevicePrimaryCtxRelease/second", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuDevicePrimaryCtxGetState/end") {
        rc = mc_device_primary_ctx_get_state(0, &flags, &active);
    }

    PARITY_RESULT("cuDevicePrimaryCtxGetState/end", "%s active %d", parity_mc_status(rc), active);
    return 0;
}
