/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * host_func.c — libmc's twin of libcuda-research probes/stream/host_func.c, with the same
 * labels.  The calls map as follows:
 *   cuInit, cuDeviceGet, cuDevicePrimaryCtxRetain, cuCtxSetCurrent -> parity_mc_init
 *   cuStreamCreate                         -> mc_stream_create
 *   cuMemHostAlloc (DEVICEMAP)             -> mc_malloc_host; the sentinel is written by
 *                                             mc_stream_write_value32 on that pointer
 *   cuMemsetD32Async (the long one)        -> mc_memcpy_async of BIG_BYTES from a host buffer
 *                                             (libmc has no memset; the ordering is the same)
 *   cuMemsetD32Async (one word)            -> mc_stream_write_value32
 *   cuLaunchHostFunc                       -> mc_launch_host_func
 *   cuStreamAddCallback                    -> mc_stream_add_callback
 *   cuStreamQuery / cuEventRecord / cuEventQuery / cuEventSynchronize / cuStreamSynchronize
 *                                          -> the mc_ calls of the same names
 * Thread counts are printed as the probe prints them, free-form: they are not compared.
 */

#define _GNU_SOURCE

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define BIG_BYTES (512u * 1024u * 1024u)

static volatile int fn_started;
static volatile int fn_done;
static volatile int fn_runs;
static volatile int cb_runs;
static volatile long fn_tid;
static volatile long cb_tid;
static volatile mc_status_t cb_status;
static volatile unsigned int fn_entry;
static volatile unsigned int fn_exit;
static volatile unsigned int *sentinel;
static int fn_sleep_ms = 100;

static long gettid_(void) {
    return syscall(SYS_gettid);
}

static void sleep_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};

    nanosleep(&ts, nullptr);
}

static int thread_count(void) {
    char line[128];
    int n = -1;
    FILE *f = fopen("/proc/self/status", "r");

    if (f == nullptr) {
        return -1;
    }

    while (fgets(line, sizeof(line), f) != nullptr) {
        if (strncmp(line, "Threads:", 8) == 0) {
            n = atoi(line + 8);
        }
    }

    fclose(f);
    return n;
}

/* Host function: samples the sentinel on entry and on exit. */
static void host_fn(void *data) {
    (void)data;
    fn_tid = gettid_();
    fn_started = 1;
    fn_entry = *sentinel;
    sleep_ms(fn_sleep_ms);
    fn_exit = *sentinel;
    fn_runs++;
    fn_done = 1;
}

static void stream_cb(mc_stream_t *st, mc_status_t status, void *data) {
    (void)st;
    (void)data;
    cb_tid = gettid_();
    cb_status = status;
    cb_runs++;
}

static void label(char *buf, size_t cap, const char *base, int n) {
    if (n == 1) {
        snprintf(buf, cap, "%s", base);
    } else {
        snprintf(buf, cap, "%s/%d", base, n);
    }
}

/* One round of the ordering test.  The sentinel values differ per round. */
static void order_round(mc_ctx_t *ctx, mc_stream_t *s, void *big, void *big_host, void *hp, int n) {
    char lbl[128];
    unsigned int sent_v = 0x100u * (unsigned)n + 2u;
    unsigned int after_v = 0x100u * (unsigned)n + 3u;

    *sentinel = 0;
    fn_started = 0;
    fn_done = 0;
    fn_runs = 0;

    label(lbl, sizeof(lbl), "cuMemsetD32Async/order_long", n);
    PARITY_SECTION(lbl) {
        PARITY_CHECK(mc_memcpy_async(ctx, big, big_host, BIG_BYTES, s) == MC_OK);
    }

    label(lbl, sizeof(lbl), "cuMemsetD32Async/order_sentinel", n);
    PARITY_SECTION(lbl) {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, hp, sent_v, 0) == MC_OK);
    }

    label(lbl, sizeof(lbl), "cuLaunchHostFunc/order", n);
    PARITY_SECTION(lbl) {
        PARITY_CHECK(mc_launch_host_func(ctx, s, host_fn, nullptr) == MC_OK);
    }

    label(lbl, sizeof(lbl), "cuMemsetD32Async/order_after", n);
    PARITY_SECTION(lbl) {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, hp, after_v, 0) == MC_OK);
    }

    label(lbl, sizeof(lbl), "cuStreamSynchronize/order", n);
    PARITY_SECTION(lbl) {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    PARITY_CHECK(fn_runs == 1);
    label(lbl, sizeof(lbl), "order/fn_entry_after_earlier_work", n);
    PARITY_RESULT(lbl, "%d", fn_entry == sent_v);
    label(lbl, sizeof(lbl), "order/fn_exit_before_later_work", n);
    PARITY_RESULT(lbl, "%d", fn_exit == sent_v);
    label(lbl, sizeof(lbl), "order/later_work_after_sync", n);
    PARITY_RESULT(lbl, "%d", *sentinel == after_v);
}

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *s;
    mc_stream_t *s2;
    void *big;
    void *big_host;
    void *hp;
    mc_status_t rc;
    long main_tid = gettid_();
    long first_fn_tid = 0;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &s) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &s2) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, 4096, &hp) == MC_OK);
    sentinel = (volatile unsigned int *)hp;
    PARITY_CHECK(mc_malloc_device(ctx, BIG_BYTES, &big) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, BIG_BYTES, &big_host) == MC_OK);

    /* Question 2, rounds 1-3, and question 1 (round 1 is the gVisor trace). */
    for (int n = 1; n <= 3; n++) {
        order_round(ctx, s, big, big_host, hp, n);
        if (n == 1) {
            first_fn_tid = fn_tid;
            PARITY_RESULT("order/fn_runs_on_main_thread", "%d", fn_tid == main_tid);
        }
    }

    /* Question 3 (part): the same stream's callback, and its thread. */
    printf("threads before cuStreamAddCallback -> %d\n", thread_count());
    PARITY_SECTION("cuStreamAddCallback/first") {
        PARITY_CHECK(mc_stream_add_callback(ctx, s, stream_cb, nullptr, 0) == MC_OK);
    }

    printf("threads after cuStreamAddCallback -> %d\n", thread_count());
    PARITY_SECTION("cuStreamSynchronize/after_callback") {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    PARITY_RESULT("cuStreamAddCallback/status_on_success", "%s", parity_mc_status(cb_status));
    PARITY_RESULT("cuStreamAddCallback/runs", "%d", cb_runs);
    PARITY_RESULT("cuStreamAddCallback/thread_is_first_fn_thread", "%d", cb_tid == first_fn_tid);

    /* A host function and a callback queued together, in that order: the
     * same thread?  Both entries are read after the synchronize. */
    cb_runs = 0;
    PARITY_SECTION("cuLaunchHostFunc/pair") {
        PARITY_CHECK(mc_launch_host_func(ctx, s, host_fn, nullptr) == MC_OK);
    }

    PARITY_SECTION("cuStreamAddCallback/pair") {
        PARITY_CHECK(mc_stream_add_callback(ctx, s, stream_cb, nullptr, 0) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/pair") {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    PARITY_RESULT("pair/callback_thread_is_host_fn_thread", "%d", cb_tid == fn_tid);
    PARITY_RESULT("pair/callback_runs", "%d", cb_runs);

    /* Flags must be 0 (the documented value); what does a nonzero one return? */
    cb_runs = 0;
    PARITY_SECTION("cuStreamAddCallback/flags_1") {
        rc = mc_stream_add_callback(ctx, s, stream_cb, nullptr, 1);
    }

    PARITY_SECTION("cuStreamSynchronize/after_flags_1") {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    PARITY_RESULT("cuStreamAddCallback/flags_1", "%s", parity_mc_status(rc));
    PARITY_RESULT("cuStreamAddCallback/flags_1_runs", "%d", cb_runs);

    /* Question 7: a host function running on the stream.  Queries from the
     * main thread while it sleeps, an event after it, then the event's
     * synchronize (the function must be done when it returns). */
    fn_sleep_ms = 300;
    fn_started = 0;
    fn_done = 0;
    PARITY_SECTION("cuLaunchHostFunc/running") {
        PARITY_CHECK(mc_launch_host_func(ctx, s, host_fn, nullptr) == MC_OK);
    }

    while (!fn_started) {
        sleep_ms(1);
    }

    PARITY_SECTION("cuStreamQuery/while_host_fn") {
        rc = mc_stream_query(ctx, s);
    }

    PARITY_RESULT("cuStreamQuery/while_host_fn", "%s", parity_mc_status(rc));
    mc_event_t *ev;
    PARITY_CHECK(mc_event_create(ctx, &ev, MC_EVENT_DISABLE_TIMING) == MC_OK);
    PARITY_SECTION("cuEventRecord/after_host_fn") {
        PARITY_CHECK(mc_event_record(ctx, ev, s) == MC_OK);
    }

    PARITY_SECTION("cuEventQuery/after_host_fn_running") {
        rc = mc_event_query(ctx, ev);
    }

    PARITY_RESULT("cuEventQuery/after_host_fn_running", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventSynchronize/after_host_fn") {
        PARITY_CHECK(mc_event_synchronize(ctx, ev) == MC_OK);
    }

    PARITY_RESULT("cuEventSynchronize/fn_done_at_return", "%d", fn_done);
    PARITY_SECTION("cuStreamQuery/after_host_fn") {
        rc = mc_stream_query(ctx, s);
    }

    PARITY_RESULT("cuStreamQuery/after_host_fn", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s2) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, ev) == MC_OK);

    PARITY_CHECK(mc_stream_destroy(ctx, s2) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big_host) == MC_OK);
    PARITY_CHECK(mc_free(ctx, hp) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
