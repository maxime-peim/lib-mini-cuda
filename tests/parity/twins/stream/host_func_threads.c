/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * host_func_threads.c — libmc's twin of libcuda-research probes/stream/host_func_threads.c, with
 * the same labels.  The contexts: device 0's primary context is parity_mc_init's; device 1's is
 * mc_device_primary_ctx_retain; the non-primary one on device 0 is mc_init_ex's, libmc's
 * cuCtxCreate.  Thread counts are printed as the
 * probe prints them, free-form: libmc's worker count is not compared.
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

struct slot {
    volatile long tid;
    volatile double t0;
    volatile double t1;
    volatile int ran;
};

static struct slot slots[4];

static long gettid_(void) {
    return syscall(SYS_gettid);
}

static double now_ms(void) {
    struct timespec ts;

    timespec_get(&ts, TIME_UTC);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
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

static void slot_fn(void *data) {
    struct slot *sl = data;

    sl->tid = gettid_();
    sl->t0 = now_ms();
    sleep_ms(300);
    sl->t1 = now_ms();
    sl->ran = 1;
}

static void wait_ran(struct slot *sl) {
    while (!sl->ran) {
        sleep_ms(1);
    }
}

int main(void) {
    mc_ctx_t *ctx0;
    mc_ctx_t *ctx1;
    mc_stream_t *s0;
    mc_stream_t *s0b;
    mc_stream_t *s1;
    mc_stream_t *s2;
    mc_ctx_t *ctx2;
    long main_tid = gettid_();

    printf("threads after cuInit -> %d\n", thread_count());
    PARITY_CHECK(parity_mc_init(&ctx0) == MC_OK);
    {
        int devs = 0;

        PARITY_CHECK(mc_device_get_count(&devs) == MC_OK);
        PARITY_CHECK(devs >= 2);
    }

    /* Context and stream creation, no launch. */
    PARITY_CHECK(mc_stream_create_with_priority(ctx0, MC_STREAM_NON_BLOCKING, 0, &s0) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx0, MC_STREAM_NON_BLOCKING, 0, &s0b) == MC_OK);
    printf("threads after dev0 primary context and streams -> %d\n", thread_count());
    PARITY_CHECK(mc_device_primary_ctx_retain(&ctx1, 1) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx1, MC_STREAM_NON_BLOCKING, 0, &s1) == MC_OK);
    printf("threads after dev1 primary context and stream -> %d\n", thread_count());
    {
        mc_init_params_t params = {.size = sizeof(mc_init_params_t),
                                   .features = PARITY_MC_FEATURES};

        PARITY_CHECK(mc_init_ex(&ctx2, &params) == MC_OK);
        PARITY_CHECK(mc_stream_create_with_priority(ctx2, MC_STREAM_NON_BLOCKING, 0, &s2) == MC_OK);
    }

    printf("threads after non-primary dev0 context and stream -> %d\n", thread_count());

    /* First launch, on dev0's primary context. */
    PARITY_SECTION("cuLaunchHostFunc/threads_ctx0") {
        PARITY_CHECK(mc_launch_host_func(ctx0, s0, slot_fn, &slots[0]) == MC_OK);
    }

    wait_ran(&slots[0]);
    printf("threads after first launch (dev0 primary) -> %d\n", thread_count());
    PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    PARITY_RESULT("threads/fn_ran_on_main_thread", "%d", slots[0].tid == main_tid);

    /* Second device, primary context: same process, another context. */
    PARITY_SECTION("cuLaunchHostFunc/threads_dev1") {
        PARITY_CHECK(mc_launch_host_func(ctx1, s1, slot_fn, &slots[1]) == MC_OK);
    }

    wait_ran(&slots[1]);
    printf("threads after launch on dev1 primary -> %d\n", thread_count());
    PARITY_CHECK(mc_stream_synchronize(ctx1, s1) == MC_OK);
    PARITY_RESULT("threads/dev1_fn_same_thread_as_dev0_fn", "%d", slots[1].tid == slots[0].tid);

    /* Non-primary context on dev0. */
    PARITY_SECTION("cuLaunchHostFunc/threads_ctx2") {
        PARITY_CHECK(mc_launch_host_func(ctx2, s2, slot_fn, &slots[2]) == MC_OK);
    }

    wait_ran(&slots[2]);
    printf("threads after launch on non-primary dev0 -> %d\n", thread_count());
    PARITY_CHECK(mc_stream_synchronize(ctx2, s2) == MC_OK);
    PARITY_RESULT("threads/nonprimary_fn_same_thread_as_dev0_fn", "%d",
                  slots[2].tid == slots[0].tid);

    /* Two functions on two streams of one context, each a 300 ms sleep. */
    slots[0].ran = 0;
    slots[3].ran = 0;
    PARITY_SECTION("cuLaunchHostFunc/two_streams_a") {
        PARITY_CHECK(mc_launch_host_func(ctx0, s0, slot_fn, &slots[0]) == MC_OK);
    }

    PARITY_SECTION("cuLaunchHostFunc/two_streams_b") {
        PARITY_CHECK(mc_launch_host_func(ctx0, s0b, slot_fn, &slots[3]) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx0, s0b) == MC_OK);
    PARITY_RESULT("streams/two_streams_one_ctx_overlap", "%d",
                  slots[0].t0 < slots[3].t1 && slots[3].t0 < slots[0].t1);
    PARITY_RESULT("streams/two_streams_one_ctx_same_thread", "%d", slots[0].tid == slots[3].tid);

    /* One function on each device at once. */
    slots[1].ran = 0;
    PARITY_SECTION("cuLaunchHostFunc/two_devices_a") {
        PARITY_CHECK(mc_launch_host_func(ctx0, s0, slot_fn, &slots[0]) == MC_OK);
    }

    PARITY_SECTION("cuLaunchHostFunc/two_devices_b") {
        PARITY_CHECK(mc_launch_host_func(ctx1, s1, slot_fn, &slots[1]) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx1, s1) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx0, s0) == MC_OK);
    PARITY_RESULT("streams/two_devices_overlap", "%d",
                  slots[0].t0 < slots[1].t1 && slots[1].t0 < slots[0].t1);
    PARITY_RESULT("streams/two_devices_same_thread", "%d", slots[0].tid == slots[1].tid);

    PARITY_CHECK(mc_stream_destroy(ctx2, s2) == MC_OK);
    PARITY_CHECK(mc_fini(ctx2) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx1, s1) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_release(1) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx0, s0b) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx0, s0) == MC_OK);
    PARITY_CHECK(mc_fini(ctx0) == MC_OK);
    return 0;
}
