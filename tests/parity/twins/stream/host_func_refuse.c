/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * host_func_refuse.c — libmc's twin of libcuda-research probes/stream/host_func_refuse.c, with the
 * same labels.  CU_STREAM_LEGACY and CU_STREAM_PER_THREAD are MC_STREAM_LEGACY and
 * MC_STREAM_PER_THREAD.  cuCtxSynchronize is mc_stream_synchronize on the default stream, where the
 * NULL-stream launches here run.
 */

#define _GNU_SOURCE

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>

static volatile int fn_runs;
static volatile int cb_runs;

static void count_fn(void *data) {
    (void)data;
    fn_runs++;
}

static void count_cb(mc_stream_t *st, mc_status_t status, void *data) {
    (void)st;
    (void)status;
    (void)data;
    cb_runs++;
}

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *s;
    mc_status_t rc;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &s) == MC_OK);

    PARITY_SECTION("cuLaunchHostFunc/null_fn") {
        rc = mc_launch_host_func(ctx, s, nullptr, nullptr);
    }

    PARITY_RESULT("cuLaunchHostFunc/null_fn", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAddCallback/null_fn") {
        rc = mc_stream_add_callback(ctx, s, nullptr, nullptr, 0);
    }

    PARITY_RESULT("cuStreamAddCallback/null_fn", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuLaunchHostFunc/null_stream") {
        rc = mc_launch_host_func(ctx, MC_STREAM_LEGACY, count_fn, nullptr);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, MC_STREAM_LEGACY) == MC_OK);
    PARITY_RESULT("cuLaunchHostFunc/null_stream", "%s runs %d", parity_mc_status(rc), fn_runs);
    PARITY_SECTION("cuStreamAddCallback/null_stream") {
        rc = mc_stream_add_callback(ctx, MC_STREAM_LEGACY, count_cb, nullptr, 0);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, MC_STREAM_LEGACY) == MC_OK);
    PARITY_RESULT("cuStreamAddCallback/null_stream", "%s runs %d", parity_mc_status(rc), cb_runs);
    /* The legacy stream: the NULL-stream handle that orders with blocking streams. */
    PARITY_SECTION("cuLaunchHostFunc/legacy_stream") {
        rc = mc_launch_host_func(ctx, MC_STREAM_LEGACY, count_fn, nullptr);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, MC_STREAM_LEGACY) == MC_OK);
    PARITY_RESULT("cuLaunchHostFunc/legacy_stream", "%s runs %d", parity_mc_status(rc), fn_runs);
    PARITY_SECTION("cuStreamAddCallback/legacy_stream") {
        rc = mc_stream_add_callback(ctx, MC_STREAM_LEGACY, count_cb, nullptr, 0);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, MC_STREAM_LEGACY) == MC_OK);
    PARITY_RESULT("cuStreamAddCallback/legacy_stream", "%s runs %d", parity_mc_status(rc), cb_runs);
    /* The per-thread stream: the calling thread's own stream. */
    PARITY_SECTION("cuLaunchHostFunc/per_thread_stream") {
        rc = mc_launch_host_func(ctx, MC_STREAM_PER_THREAD, count_fn, nullptr);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, MC_STREAM_PER_THREAD) == MC_OK);
    PARITY_RESULT("cuLaunchHostFunc/per_thread_stream", "%s runs %d", parity_mc_status(rc),
                  fn_runs);
    PARITY_SECTION("cuStreamAddCallback/per_thread_stream") {
        rc = mc_stream_add_callback(ctx, MC_STREAM_PER_THREAD, count_cb, nullptr, 0);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, MC_STREAM_PER_THREAD) == MC_OK);
    PARITY_RESULT("cuStreamAddCallback/per_thread_stream", "%s runs %d", parity_mc_status(rc),
                  cb_runs);

    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
