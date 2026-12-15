/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_hostfn_test — mc_launch_host_func and mc_stream_add_callback on the context's worker
 * (stream/hostfn.c): a function waits for the release of its stream's position and runs
 * on the worker, not the caller; the stream's query is not ready until it returns; one
 * worker per context, shared by its streams, and one per context apart; the calls libcuda
 * refuses from a function (allocation, a synchronize of its own stream) return
 * MC_ENOT_PERMITTED; the callback's status and flags; a NULL function runs nothing.
 * No GPU: the channel release and the wait are wrapped.  The release hands out points on
 * a fake channel, and the wait for a point returns once the test has released it.
 * libcuda-research cards/stream/cuLaunchHostFunc.md is the reference.
 */

#define _GNU_SOURCE /* usleep */

#include "context/context.h"
#include "stream/hostfn.h"
#include "stream/stream.h"

#include <mc/mc.h>
#include <mc/mc_stream.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* The fake channels: their addresses are the points' channels; `released` is the highest
 * payload the test has let the GPU reach on any of them. */
static char chan_a[1];
static char chan_b[1];
static volatile uint32_t released;
static volatile int fault_chan; /* nonzero: waits on chan_b report MC_ELAUNCH_FAILED */
static uint32_t next_payload = 1;
static int release_on_b;        /* the next releases are on chan_b */
static int releases;
static uint32_t cells[8];
static int cells_taken;

/* Wrapped: the process is up, the context has no fault, and streams take the release and
 * the cell from the fakes. */
mc_status_t __wrap_mc__process_state(void);
mc_status_t __wrap_mc__ctx_fault(const mc_ctx_t *ctx);
mc_status_t __wrap_mc__stream_release(mc_stream_t *s, mc_point_t *out);
mc_status_t __wrap_mc__channel_wait(const mc_channel_t *ch, uint32_t payload);
volatile uint32_t *__wrap_mc__prefetch_take_cell(mc_ctx_t *ctx);

mc_status_t __wrap_mc__process_state(void) {
    return MC_OK;
}

mc_status_t __wrap_mc__ctx_fault(const mc_ctx_t *ctx) {
    (void)ctx;
    return MC_OK;
}

mc_status_t __wrap_mc__stream_release(mc_stream_t *s, mc_point_t *out) {
    (void)s;
    releases++;
    *out = (mc_point_t){(const mc_channel_t *)(release_on_b ? chan_b : chan_a), next_payload++};
    return MC_OK;
}

mc_status_t __wrap_mc__channel_wait(const mc_channel_t *ch, uint32_t payload) {
    if (fault_chan && (const void *)ch == chan_b) {
        return MC_ELAUNCH_FAILED;
    }

    while ((int32_t)(released - payload) < 0) {
        usleep(100);
    }

    return MC_OK;
}

volatile uint32_t *__wrap_mc__prefetch_take_cell(mc_ctx_t *ctx) {
    (void)ctx;
    return cells_taken < 8 ? &cells[cells_taken++] : nullptr;
}

/* What the functions saw. */
static struct {
    int runs;
    long tid;
    uint32_t cell_at_entry;
    mc_status_t query_in_fn;
    mc_status_t sync_self_in_fn;
    mc_status_t alloc_in_fn;
    mc_status_t sync_other_in_fn;
    int on_worker_in_fn;
    int on_worker_other_in_fn;
    mc_status_t wait_running_in_fn;
    mc_status_t wait_done_in_fn;
    mc_status_t sync_future_in_fn;
    mc_status_t fini_in_fn;
} seen;

static long tid_now(void) {
    return (long)pthread_self();
}

static void fn_record(void *ud) {
    (void)ud;
    seen.runs++;
    seen.tid = tid_now();
    seen.cell_at_entry = cells[0];
}

/* Calls the library refuses from a function, and one it allows. */
static mc_ctx_t *ctx2;
static mc_ctx_t *refusal_ctx;
static mc_stream_t *refusal_self;
static mc_stream_t *refusal_other;
static mc_stream_t *future; /* its count is one the worker has not yet produced */
static void *alloc_out;

static void fn_refusals(void *ud) {
    uint32_t done = *mc__hostfn_cell(refusal_ctx); /* the counts before this function's */

    (void)ud;
    seen.runs++;
    seen.on_worker_in_fn = mc__ctx_on_worker(refusal_ctx);
    seen.on_worker_other_in_fn = mc__ctx_on_worker(ctx2);
    seen.query_in_fn = mc_stream_query(refusal_ctx, refusal_self);
    seen.sync_self_in_fn = mc_stream_synchronize(refusal_ctx, refusal_self);
    seen.alloc_in_fn = mc_malloc_host(refusal_ctx, 4096, &alloc_out);
    seen.sync_other_in_fn = mc_stream_query(refusal_ctx, refusal_other);
    /* A wait for this function's own count, or a later one, can never end: refused. */
    seen.wait_running_in_fn = mc__hostfn_wait(refusal_ctx, done + 1);
    seen.wait_done_in_fn = mc__hostfn_wait(refusal_ctx, done);
    seen.sync_future_in_fn = mc_stream_synchronize(refusal_ctx, future);
    seen.fini_in_fn = mc_fini(refusal_ctx);
}

static int callbacks;
static mc_status_t cb_status;
static mc_stream_t *cb_handle;

static void cb_record(mc_stream_t *s, mc_status_t status, void *ud) {
    (void)ud;
    callbacks++;
    cb_status = status;
    cb_handle = s;
}

static void reset_seen(void) {
    memset(&seen, 0, sizeof(seen));
    releases = 0;
}

static void wait_runs(int n) {
    for (int i = 0; i < 100000 && seen.runs < n; i++) {
        usleep(100);
    }
}

static mc_ctx_t *ctx;
static mc_stream_t *s;
static mc_stream_t *s2;
static mc_stream_t *foreign;
static long worker_a;

static void setup(void) {
    ctx = calloc(1, sizeof(mc_ctx_t));
    ctx2 = calloc(1, sizeof(mc_ctx_t));
    s = calloc(1, sizeof(mc_stream_t));
    s2 = calloc(1, sizeof(mc_stream_t));
    foreign = calloc(1, sizeof(mc_stream_t));
    future = calloc(1, sizeof(mc_stream_t));
    s->ctx = ctx;
    s2->ctx = ctx;
    foreign->ctx = ctx2;
    future->ctx = ctx;
    refusal_ctx = ctx;
}

static void teardown(void) {
    /* Joins the workers: every function queued has run first. */
    mc__hostfn_fini(ctx);
    mc__hostfn_fini(ctx2);
    EXPECT(ctx->hostfn == nullptr && ctx2->hostfn == nullptr);
    free(future);
    free(foreign);
    free(s2);
    free(s);
    free(ctx2);
    free(ctx);
}

/* A function waits for its stream's release, runs on the worker and stores its count; the
 * stream is not ready until it returns.  A NULL function queues nothing. */
static void order_and_completion(void) {
    EXPECT(mc_launch_host_func(ctx, s, nullptr, nullptr) == MC_OK);
    EXPECT(releases == 0);

    reset_seen();
    EXPECT(mc_launch_host_func(ctx, s, fn_record, nullptr) == MC_OK);
    EXPECT(releases == 1);
    EXPECT(s->hf_payload == 1 && s->hf_unacquired);
    usleep(20000);
    EXPECT(seen.runs == 0);                          /* the release is not reached */
    EXPECT(mc_stream_query(ctx, s) == MC_ENOTREADY); /* the stream is not ready */
    released = 1000000;
    wait_runs(1);
    EXPECT(seen.runs == 1);
    EXPECT(seen.tid != tid_now());   /* not the launching thread */
    EXPECT(seen.cell_at_entry == 0); /* the count is stored after it returns */
    EXPECT(mc__hostfn_done(ctx, 1));
    EXPECT(mc_stream_query(ctx, s) == MC_OK);
    worker_a = seen.tid;
}

/* Streams of one context share its worker; a second context has its own worker and cell. */
static void worker_per_context(void) {
    reset_seen();
    EXPECT(mc_launch_host_func(ctx, s2, fn_record, nullptr) == MC_OK);
    wait_runs(1);
    EXPECT(seen.runs == 1 && seen.tid == worker_a);
    EXPECT(mc__hostfn_done(ctx, 2) && cells[0] == 2);

    reset_seen();
    EXPECT(mc_launch_host_func(ctx2, foreign, fn_record, nullptr) == MC_OK);
    wait_runs(1);
    EXPECT(seen.runs == 1 && seen.tid != worker_a);
    EXPECT(cells_taken == 2);
}

/* From inside a function: its own stream is not ready, its own synchronize and an allocation
 * are refused (MC_ENOT_PERMITTED, where libcuda hangs for the synchronize), and another
 * stream's query is allowed. */
static void refusals_from_fn(void) {
    refusal_self = s;
    refusal_other = s2;
    future->hf_payload = 4; /* later than the function's own count, 3 */
    reset_seen();
    EXPECT(mc_launch_host_func(ctx, s, fn_refusals, nullptr) == MC_OK);
    wait_runs(1);
    EXPECT(seen.runs == 1);
    EXPECT(seen.on_worker_in_fn == 1);
    EXPECT(seen.on_worker_other_in_fn == 0); /* keyed to the context: ctx2 is not this worker's */
    EXPECT(seen.query_in_fn == MC_ENOTREADY);
    EXPECT(seen.sync_self_in_fn == MC_ENOT_PERMITTED);
    EXPECT(seen.alloc_in_fn == MC_ENOT_PERMITTED);
    EXPECT(seen.sync_other_in_fn == MC_OK);
    EXPECT(seen.wait_running_in_fn == MC_ENOT_PERMITTED);
    EXPECT(seen.wait_done_in_fn == MC_OK);
    EXPECT(seen.sync_future_in_fn == MC_ENOT_PERMITTED); /* a stream waiting on a later count */
    EXPECT(seen.fini_in_fn == MC_ENOT_PERMITTED);        /* the context is not torn down */
    EXPECT(ctx->hostfn != nullptr);
    EXPECT(mc__ctx_on_worker(ctx) == 0);                 /* not the caller's thread */
}

/* A callback gets MC_OK when its wait returns; flags and a NULL callback queue nothing. */
static void callback_status_and_flags(void) {
    int before = releases;

    callbacks = 0;
    EXPECT(mc_stream_add_callback(ctx, s, cb_record, nullptr, 1) == MC_EINVAL);
    EXPECT(mc_stream_add_callback(ctx, s, nullptr, nullptr, 0) == MC_EINVAL);
    EXPECT(releases == before);
    EXPECT(mc_stream_add_callback(ctx, s, cb_record, nullptr, 0) == MC_OK);
    EXPECT(releases == before + 1);
    for (int i = 0; i < 100000 && callbacks < 1; i++) {
        usleep(100);
    }

    EXPECT(callbacks == 1 && cb_status == MC_OK);
    EXPECT(cb_handle == s); /* the handle the caller gave, not libmc's record */
}

/* A channel fault: the callback gets the fault's status and a function queued behind it does
 * not run (unmeasured in libcuda; see stream/hostfn.c). */
static void fault_status_skips_fn(void) {
    release_on_b = 1;
    fault_chan = 1;
    reset_seen();
    EXPECT(mc_stream_add_callback(ctx, s2, cb_record, nullptr, 0) == MC_OK);
    EXPECT(mc_launch_host_func(ctx, s2, fn_record, nullptr) == MC_OK);
    for (int i = 0; i < 100000 && callbacks < 2; i++) {
        usleep(100);
    }

    EXPECT(callbacks == 2 && cb_status == MC_ELAUNCH_FAILED);
    EXPECT(seen.runs == 0);
    fault_chan = 0;
    release_on_b = 0;
}

/* A stream of another context is refused, and nothing is queued. */
static void foreign_stream_refused(void) {
    int before = releases;

    EXPECT(mc_launch_host_func(ctx, foreign, fn_record, nullptr) == MC_EINVAL);
    EXPECT(mc_stream_add_callback(ctx, foreign, cb_record, nullptr, 0) == MC_EINVAL);
    EXPECT(releases == before);
}

int main(void) {
    setup();
    order_and_completion();
    worker_per_context();
    refusals_from_fn();
    callback_status_and_flags();
    fault_status_skips_fn();
    foreign_stream_refused();
    teardown();
    if (failures == 0) {
        printf("mc_hostfn_test: all checks passed\n");
    }

    return failures == 0 ? 0 : 1;
}
