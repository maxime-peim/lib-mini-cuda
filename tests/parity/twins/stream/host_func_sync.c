/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * host_func_sync.c — libmc's twin of libcuda-research probes/stream/host_func_sync.c, with the same
 * labels.  libcuda's cuStreamSynchronize on the function's own stream never returns (TIMEOUT);
 * libmc refuses it from the function with MC_ENOT_PERMITTED (an intended difference on the
 * card, and a Beyond entry).  The main thread still waits at most 5 seconds, as the probe does.
 */

#define _GNU_SOURCE

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <time.h>
#include <unistd.h>

static volatile int fn_ran;
static volatile int fn_returned;
static volatile mc_status_t fn_rc;
static mc_ctx_t *g_ctx;
static mc_stream_t *self_stream;

static void sync_fn(void *data) {
    (void)data;
    fn_rc = mc_stream_synchronize(g_ctx, self_stream);
    fn_ran = 1;
    fn_returned = 1;
}

int main(void) {
    mc_ctx_t *ctx;
    struct timespec ts = {0, 10000000L};

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    g_ctx = ctx;
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &self_stream) ==
                 MC_OK);
    PARITY_SECTION("cuLaunchHostFunc/sync_self") {
        PARITY_CHECK(mc_launch_host_func(ctx, self_stream, sync_fn, nullptr) == MC_OK);
    }

    for (int i = 0; i < 500 && !fn_returned; i++) {
        nanosleep(&ts, nullptr);
    }

    if (!fn_returned) {
        PARITY_RESULT("host_fn/sync_self", "%s", "TIMEOUT");
        fflush(stdout);
        _exit(0);
    }

    PARITY_RESULT("host_fn/sync_self", "%s", parity_mc_status(fn_rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, self_stream) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, self_stream) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
