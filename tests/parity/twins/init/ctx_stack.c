/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * ctx_stack.c — libmc's twin of libcuda-research's probes/init/ctx_stack.c, with the same
 * labels: the calling thread's current-context stack.
 *
 *   cuCtxGetCurrent, SetCurrent, PushCurrent, PopCurrent  ->  mc_ctx_*_current
 *   cuDevicePrimaryCtxRetain/Release  ->  mc_device_primary_ctx_retain/release
 *   cuCtxCreate/cuCtxDestroy          ->  mc_init_ex/mc_fini
 *
 * The probe's per-process cases (get_null_out, pop_null_out, destroy_top, destroy_under)
 * run here in the main process, at the probe's place: libmc does not fault on them, and
 * each leaves the stack empty, as a fresh process has it.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

static mc_ctx_t *a;
static mc_ctx_t *b;

static const char *which(const mc_ctx_t *c) {
    return c == nullptr ? "nil" : c == a ? "A" : c == b ? "B" : "other";
}

static void got(const char *label, mc_status_t rc, const mc_ctx_t *c) {
    PARITY_RESULT(label, "%s %s", parity_mc_status(rc), which(c));
}

static void current(const char *label) {
    mc_ctx_t *c = nullptr;
    mc_status_t rc = mc_ctx_get_current(&c);

    got(label, rc, c);
}

/* The probe prints a status by number after libcuda's teardown, where cuGetErrorName names
 * nothing, and by name otherwise. */
static void status(const char *label, mc_status_t rc, bool unnamed) {
    if (unnamed) {
        PARITY_RESULT(label, "unnamed %d", (int)rc);
    } else {
        PARITY_RESULT(label, "%s", parity_mc_status(rc));
    }
}

static void states(const char *get, const char *set, const char *push, const char *pop, mc_ctx_t *h,
                   bool unnamed) {
    mc_ctx_t *c = nullptr;

    status(get, mc_ctx_get_current(&c), unnamed);
    status(set, mc_ctx_set_current(h), unnamed);
    status(push, mc_ctx_push_current(h), unnamed);
    status(pop, mc_ctx_pop_current(&c), unnamed);
}

static void at_exit(void) {
    states("cuCtxGetCurrent/state/deinit", "cuCtxSetCurrent/state/deinit",
           "cuCtxPushCurrent/state/deinit", "cuCtxPopCurrent/state/deinit", a, true);
    fflush(stdout);
}

static void *other_thread(void *arg) {
    (void)arg;
    current("cuCtxGetCurrent/other_thread");
    return nullptr;
}

int main(void) {
    mc_init_params_t params = {.size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES};
    mc_ctx_t *c = nullptr;
    mc_status_t rc = MC_OK;
    pthread_t t;

    PARITY_CHECK(atexit(at_exit) == 0);
    states("cuCtxGetCurrent/state/pre_init", "cuCtxSetCurrent/state/pre_init",
           "cuCtxPushCurrent/state/pre_init", "cuCtxPopCurrent/state/pre_init", nullptr, false);

    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_retain(&a, 0) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_retain(&b, 1) == MC_OK);

    /* get_null_out */
    PARITY_SECTION("cuCtxGetCurrent/null_out") {
        rc = mc_ctx_get_current(nullptr);
    }

    PARITY_RESULT("cuCtxGetCurrent/null_out", "%s", parity_mc_status(rc));

    /* pop_null_out */
    PARITY_CHECK(mc_ctx_push_current(a) == MC_OK);
    PARITY_SECTION("cuCtxPopCurrent/null_out") {
        rc = mc_ctx_pop_current(nullptr);
    }

    PARITY_RESULT("cuCtxPopCurrent/null_out", "%s", parity_mc_status(rc));
    current("cuCtxGetCurrent/after_pop_null_out");

    /* destroy_top */
    {
        mc_ctx_t *made = nullptr;

        PARITY_CHECK(mc_ctx_push_current(a) == MC_OK);
        PARITY_CHECK(mc_init_ex(&made, &params) == MC_OK);
        current("cuCtxGetCurrent/destroy_top_created");
        status("cuCtxDestroy/destroy_top", mc_fini(made), false);
        current("cuCtxGetCurrent/destroy_top_after");
        PARITY_CHECK(mc_ctx_pop_current(&c) == MC_OK);
    }

    /* destroy_under */
    {
        mc_ctx_t *made = nullptr;
        static const char *labels[] = {"cuCtxPopCurrent/destroy_under_1",
                                       "cuCtxPopCurrent/destroy_under_2",
                                       "cuCtxPopCurrent/destroy_under_3"};

        PARITY_CHECK(mc_init_ex(&made, &params) == MC_OK);
        PARITY_CHECK(mc_ctx_push_current(a) == MC_OK);
        status("cuCtxDestroy/destroy_under", mc_fini(made), false);
        for (int k = 0; k < 3; k++) {
            c = nullptr;
            rc = mc_ctx_pop_current(&c);
            PARITY_RESULT(labels[k], "%s %s", parity_mc_status(rc),
                          c != nullptr && c == made ? "made" : which(c));
        }
    }

    /* The empty stack. */
    current("cuCtxGetCurrent/empty");
    rc = mc_ctx_set_current(nullptr);
    PARITY_RESULT("cuCtxSetCurrent/null_empty", "%s", parity_mc_status(rc));
    current("cuCtxGetCurrent/after_set_null_empty");
    c = b;
    rc = mc_ctx_pop_current(&c);
    got("cuCtxPopCurrent/empty", rc, c);
    rc = mc_ctx_push_current(nullptr);
    PARITY_RESULT("cuCtxPushCurrent/null", "%s", parity_mc_status(rc));
    current("cuCtxGetCurrent/after_push_null");

    /* Set on an empty stack, then pop: is it a push? */
    rc = mc_ctx_set_current(a);
    PARITY_RESULT("cuCtxSetCurrent/a_empty", "%s", parity_mc_status(rc));
    c = nullptr;
    rc = mc_ctx_pop_current(&c);
    got("cuCtxPopCurrent/after_set_empty", rc, c);
    current("cuCtxGetCurrent/after_set_pop");

    /* Push A, set B: does B replace A, leaving one entry? */
    PARITY_CHECK(mc_ctx_push_current(a) == MC_OK);
    rc = mc_ctx_set_current(b);
    PARITY_RESULT("cuCtxSetCurrent/b_over_a", "%s", parity_mc_status(rc));
    current("cuCtxGetCurrent/after_set_over");
    c = nullptr;
    rc = mc_ctx_pop_current(&c);
    got("cuCtxPopCurrent/after_set_over", rc, c);
    current("cuCtxGetCurrent/after_set_over_pop");

    /* Push A, push B, set NULL: is it a pop (A current)? */
    PARITY_CHECK(mc_ctx_push_current(a) == MC_OK);
    PARITY_CHECK(mc_ctx_push_current(b) == MC_OK);
    rc = mc_ctx_set_current(nullptr);
    PARITY_RESULT("cuCtxSetCurrent/null_two", "%s", parity_mc_status(rc));
    current("cuCtxGetCurrent/after_set_null_two");
    rc = mc_ctx_set_current(nullptr);
    PARITY_RESULT("cuCtxSetCurrent/null_one", "%s", parity_mc_status(rc));
    current("cuCtxGetCurrent/after_set_null_one");

    /* Three entries, popped in order. */
    PARITY_CHECK(mc_ctx_push_current(a) == MC_OK);
    PARITY_CHECK(mc_ctx_push_current(b) == MC_OK);
    PARITY_CHECK(mc_ctx_push_current(a) == MC_OK);
    for (int k = 0; k < 4; k++) {
        static const char *labels[] = {"cuCtxPopCurrent/three_1", "cuCtxPopCurrent/three_2",
                                       "cuCtxPopCurrent/three_3", "cuCtxPopCurrent/three_4"};
        c = nullptr;
        rc = mc_ctx_pop_current(&c);
        got(labels[k], rc, c);
    }

    /* Another thread, with A current here. */
    PARITY_CHECK(mc_ctx_push_current(a) == MC_OK);
    PARITY_CHECK(pthread_create(&t, nullptr, other_thread, nullptr) == 0);
    PARITY_CHECK(pthread_join(t, nullptr) == 0);
    current("cuCtxGetCurrent/this_thread");
    PARITY_CHECK(mc_ctx_pop_current(&c) == MC_OK);

    PARITY_CHECK(mc_device_primary_ctx_release(1) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_release(0) == MC_OK);
    return 0;
}
