/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * host_func_call.c — libmc's twin of libcuda-research probes/stream/host_func_call.c, with the
 * same labels.  Calls: cuStreamQuery -> mc_stream_query; cuMemsetD32Async ->
 * mc_stream_write_value32 (libmc has no memset); cuEventRecord/Query and cuStreamSynchronize -> the
 * mc_ calls of the same names; cuMemAlloc/cuMemFree -> mc_malloc_device/mc_free.
 *
 * cuCtxGetCurrent -> mc_ctx_get_current, which a host function or callback is refused.
 */

#define _GNU_SOURCE

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum call_kind {
    CALL_QUERY_SELF,
    CALL_QUERY_OTHER,
    CALL_MEMSET_OTHER,
    CALL_EVENT_RECORD,
    CALL_EVENT_QUERY,
    CALL_MEMALLOC,
    CALL_CTX_GET_CURRENT,
    CALL_SYNC_OTHER_IDLE,
    CALL_MEMALLOC_ASYNC,
    CALL_HOST_REGISTER,
    CALL_FREE_PRE,
    CALL_COUNT
};

static const char *call_names[CALL_COUNT] = {
    "query_self",     "query_other",   "memset_other",    "event_record",
    "event_query",    "memalloc",      "ctx_get_current", "sync_other_idle",
    "memalloc_async", "host_register", "free_pre",
};

static mc_ctx_t *g_ctx;
static mc_stream_t *self_stream;
static mc_stream_t *other_stream;
static void *other_buf;
static mc_event_t *other_event;
static volatile int kind;
static volatile int fn_ran;
static volatile mc_status_t fn_rc;
static volatile mc_status_t cb_rc;
static volatile int cb_ran;
static volatile int cb_kind;
static volatile int fn_has_result;
static volatile int cb_has_result;
static void *pre_buf; /* allocated before the launch; fn frees it (free_pre) */
static void *async_p; /* fn's mc_malloc_async (memalloc_async) */
static void *reg_mem; /* fn's mc_host_register (host_register) */

/* Perform the call selected by `k`; returns its status. */
static mc_status_t do_call(int k, mc_stream_t *self) {
    mc_status_t rc = MC_OK;
    void *p = nullptr;

    switch (k) {
    case CALL_QUERY_SELF:
        rc = mc_stream_query(g_ctx, self);
        break;
    case CALL_QUERY_OTHER:
        rc = mc_stream_query(g_ctx, other_stream);
        break;
    case CALL_MEMSET_OTHER:
        rc = mc_stream_write_value32(g_ctx, other_stream, other_buf, 1u, 0);
        break;
    case CALL_EVENT_RECORD:
        rc = mc_event_record(g_ctx, other_event, other_stream);
        break;
    case CALL_EVENT_QUERY:
        rc = mc_event_query(g_ctx, other_event);
        break;
    case CALL_MEMALLOC:
        rc = mc_malloc_device(g_ctx, 4096, &p);
        if (rc == MC_OK) {
            rc = mc_free(g_ctx, p);
        }

        break;
    case CALL_CTX_GET_CURRENT: {
        mc_ctx_t *current = nullptr;
        rc = mc_ctx_get_current(&current);
        break;
    }
    case CALL_SYNC_OTHER_IDLE:
        rc = mc_stream_synchronize(g_ctx, other_stream);
        break;
    case CALL_MEMALLOC_ASYNC:
        rc = mc_malloc_async(g_ctx, 4096, other_stream, &async_p);
        break;
    case CALL_HOST_REGISTER:
        rc = mc_host_register(g_ctx, reg_mem, 4096, 0);
        break;
    case CALL_FREE_PRE:
        rc = mc_free(g_ctx, pre_buf);
        break;
    default:
        break;
    }

    return rc;
}

static void call_fn(void *data) {
    (void)data;
    fn_rc = do_call(kind, self_stream);
    fn_has_result = 1;

    fn_ran = 1;
}

static void call_cb(mc_stream_t *st, mc_status_t status, void *data) {
    (void)status;
    (void)data;
    cb_rc = do_call(cb_kind, st);
    cb_has_result = 1;

    cb_ran = 1;
}

int main(void) {
    mc_ctx_t *ctx;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    g_ctx = ctx;
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &self_stream) ==
                 MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &other_stream) ==
                 MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, 4096, &other_buf) == MC_OK);
    PARITY_CHECK(mc_event_create(ctx, &other_event, MC_EVENT_DISABLE_TIMING) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, other_stream) == MC_OK);
    reg_mem = aligned_alloc(4096, 4096);
    PARITY_CHECK(reg_mem != nullptr);

    for (int k = 0; k < CALL_COUNT; k++) {
        char lbl[96];

        kind = k;
        fn_ran = 0;
        fn_has_result = 0;
        async_p = nullptr;
        if (k == CALL_FREE_PRE) {
            PARITY_CHECK(mc_malloc_device(ctx, 4096, &pre_buf) == MC_OK);
        }

        snprintf(lbl, sizeof(lbl), "cuLaunchHostFunc/call_%s", call_names[k]);
        PARITY_SECTION(lbl) {
            PARITY_CHECK(mc_launch_host_func(ctx, self_stream, call_fn, nullptr) == MC_OK);
        }

        PARITY_SECTION("cuStreamSynchronize/after_call") {
            PARITY_CHECK(mc_stream_synchronize(ctx, self_stream) == MC_OK);
        }

        PARITY_CHECK(fn_ran == 1);
        if (fn_has_result) {
            snprintf(lbl, sizeof(lbl), "host_fn/call_%s", call_names[k]);
            PARITY_RESULT(lbl, "%s", parity_mc_status(fn_rc));
        }

        /* A refused free left pre_buf to this side: free it here, outside the function. */
        if (k == CALL_FREE_PRE && fn_rc != MC_OK) {
            PARITY_CHECK(mc_free(ctx, pre_buf) == MC_OK);
        }
    }

    free(reg_mem);

    /* Callbacks: the same cases a callback is most likely to make. */
    for (int k = 0; k < CALL_COUNT; k++) {
        char lbl[96];

        if (k != CALL_QUERY_SELF && k != CALL_MEMSET_OTHER && k != CALL_CTX_GET_CURRENT) {
            continue;
        }

        cb_kind = k;
        cb_ran = 0;
        cb_has_result = 0;
        snprintf(lbl, sizeof(lbl), "cuStreamAddCallback/call_%s", call_names[k]);
        PARITY_SECTION(lbl) {
            PARITY_CHECK(mc_stream_add_callback(ctx, self_stream, call_cb, nullptr, 0) == MC_OK);
        }

        PARITY_SECTION("cuStreamSynchronize/after_cb_call") {
            PARITY_CHECK(mc_stream_synchronize(ctx, self_stream) == MC_OK);
        }

        PARITY_CHECK(cb_ran == 1);
        if (cb_has_result) {
            snprintf(lbl, sizeof(lbl), "callback/call_%s", call_names[k]);
            PARITY_RESULT(lbl, "%s", parity_mc_status(cb_rc));
        }
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, other_stream) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, other_event) == MC_OK);
    PARITY_CHECK(mc_free(ctx, other_buf) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, other_stream) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, self_stream) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
