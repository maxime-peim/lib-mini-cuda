/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_current_ctx_test — the per-thread current-context stack against libcuda's
 * answers (libcuda-research init/ctx_stack; stream/host_func_call, where
 * cuCtxGetCurrent from a host function is NOT_PERMITTED).  No GPU: context/current.c
 * is linked alone, and the worker check and the process state are variables here.
 */

#include "context/context.h"

#include <mc/mc.h>

#include <stdio.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static bool in_worker;
static mc_status_t process_state = MC_OK;
/* Stand-ins: the stack only stores the pointers. */
static char obj_a;
static char obj_b;

bool mc__ctx_on_any_worker(void) {
    return in_worker;
}

mc_status_t mc__process_state(void) {
    return process_state;
}

int main(void) {
    mc_ctx_t *a = (mc_ctx_t *)&obj_a;
    mc_ctx_t *b = (mc_ctx_t *)&obj_b;
    mc_ctx_t *cur = b;

    /* Before mc_driver_init and after exit, every call is the state, arguments unread. */
    process_state = MC_ENOT_INITIALIZED;
    EXPECT(mc_ctx_get_current(&cur) == MC_ENOT_INITIALIZED);
    EXPECT(mc_ctx_set_current(nullptr) == MC_ENOT_INITIALIZED);
    EXPECT(mc_ctx_push_current(nullptr) == MC_ENOT_INITIALIZED);
    EXPECT(mc_ctx_pop_current(&cur) == MC_ENOT_INITIALIZED);
    process_state = MC_EDEINITIALIZED;
    EXPECT(mc_ctx_push_current(a) == MC_EDEINITIALIZED);
    EXPECT(mc_ctx_get_current(&cur) == MC_EDEINITIALIZED);
    process_state = MC_OK;
    EXPECT(cur == b);

    /* Empty stack: no current context; pop is MC_ECONTEXT; NULL set is a no-op. */
    EXPECT(mc_ctx_get_current(&cur) == MC_OK && cur == nullptr);
    cur = b;
    EXPECT(mc_ctx_pop_current(&cur) == MC_ECONTEXT && cur == b);
    EXPECT(mc_ctx_set_current(nullptr) == MC_OK);
    EXPECT(mc_ctx_get_current(nullptr) == MC_EINVAL);
    EXPECT(mc_ctx_push_current(nullptr) == MC_EINVAL);

    /* Push, then set replaces the top, then set NULL pops it. */
    EXPECT(mc_ctx_push_current(a) == MC_OK);
    EXPECT(mc_ctx_get_current(&cur) == MC_OK && cur == a);
    EXPECT(mc_ctx_set_current(b) == MC_OK);
    EXPECT(mc_ctx_get_current(&cur) == MC_OK && cur == b);
    EXPECT(mc_ctx_push_current(a) == MC_OK);
    EXPECT(mc_ctx_pop_current(&cur) == MC_OK && cur == a);
    EXPECT(mc_ctx_set_current(nullptr) == MC_OK);
    EXPECT(mc_ctx_get_current(&cur) == MC_OK && cur == nullptr);

    /* Depth beyond the first growth of the stack. */
    for (int k = 0; k < 20; k++) {
        EXPECT(mc_ctx_push_current(a) == MC_OK);
    }

    for (int k = 0; k < 20; k++) {
        EXPECT(mc_ctx_pop_current(&cur) == MC_OK && cur == a);
    }

    EXPECT(mc_ctx_pop_current(&cur) == MC_ECONTEXT);

    /* A host function or callback: get is refused, as libcuda's is. */
    EXPECT(mc_ctx_push_current(a) == MC_OK);
    in_worker = true;
    cur = b;
    EXPECT(mc_ctx_get_current(&cur) == MC_ENOT_PERMITTED && cur == b);
    in_worker = false;

    /* A NULL output still pops (cuCtxPopCurrent(NULL), init/ctx_stack). */
    EXPECT(mc_ctx_pop_current(nullptr) == MC_OK);
    EXPECT(mc_ctx_get_current(&cur) == MC_OK && cur == nullptr);

    /* Set on an empty stack pushes: a pop returns it and empties the stack. */
    EXPECT(mc_ctx_set_current(a) == MC_OK);
    EXPECT(mc_ctx_pop_current(&cur) == MC_OK && cur == a);
    EXPECT(mc_ctx_pop_current(&cur) == MC_ECONTEXT);

    /* mc_fini pops its context at the top only; under the top the entry stays and a later
     * pop returns it (init/ctx_stack destroy_top, destroy_under). */
    EXPECT(mc_ctx_push_current(b) == MC_OK);
    EXPECT(mc_ctx_push_current(a) == MC_OK);
    mc__ctx_pop_if_current(a);
    EXPECT(mc_ctx_get_current(&cur) == MC_OK && cur == b);
    EXPECT(mc_ctx_push_current(a) == MC_OK);
    mc__ctx_pop_if_current(b);
    EXPECT(mc_ctx_pop_current(&cur) == MC_OK && cur == a);
    EXPECT(mc_ctx_pop_current(&cur) == MC_OK && cur == b);
    EXPECT(mc_ctx_pop_current(&cur) == MC_ECONTEXT);

    if (failures != 0) {
        printf("mc_current_ctx_test: %d failure(s)\n", failures);
        return 1;
    }

    printf("mc_current_ctx_test: OK\n");
    return 0;
}
