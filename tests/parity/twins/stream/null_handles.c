/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * null_handles.c — libmc's twin of libcuda-research's probes/stream/null_handles.c, with
 * the same labels in the probe's order: the NULL, MC_STREAM_LEGACY and MC_STREAM_PER_THREAD
 * handles, NULL events, and NULL and special-stream destroys, with and without a context.
 *
 *   no_ctx  a NULL context: libcuda's "no current context".  libmc takes a stream's
 *           context from a live handle, so only the NULL and special handles have none
 *           (MC_ECONTEXT).
 *   ctx     the live context.
 *
 * The probe runs each case in a process of its own; here they run one after another in
 * one process, which none of them changes for the next.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <string.h>

struct env {
    mc_stream_t *s;
    mc_event_t *ev_a;
    void *mem;     /* 4 bytes of zero for the value calls */
    void *managed; /* managed memory for the attach */
};

static void noop_cb(mc_stream_t *st, mc_status_t status, void *data) {
    (void)st;
    (void)status;
    (void)data;
}

static void noop_host(void *data) {
    (void)data;
}

int main(void) {
    mc_ctx_t *live = nullptr;
    struct env env = {};
    unsigned v_u = 0;
    int v_i = 0;
    uint64_t v_ull = 0;
    mc_ctx_t *v_ctx = nullptr;
    int v_dev = 0;
    void *zero = nullptr;
    mc_stream_batch_mem_op_t op;
    mc_stream_attr_value_t attr;
    mc_status_t rc;

    PARITY_CHECK(parity_mc_init(&live) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(live, MC_STREAM_NON_BLOCKING, 0, &env.s) == MC_OK);
    PARITY_CHECK(mc_event_create(live, &env.ev_a, MC_EVENT_DEFAULT) == MC_OK);
    PARITY_CHECK(mc_event_record(live, env.ev_a, env.s) == MC_OK);
    /* Zeroed by a copy, as the probe's cuMemcpyHtoD. */
    PARITY_CHECK(mc_malloc_device(live, 4, &env.mem) == MC_OK);
    PARITY_CHECK(mc_malloc_host(live, 4, &zero) == MC_OK);
    *(uint32_t *)zero = 0;
    PARITY_CHECK(mc_memcpy_async(live, env.mem, zero, 4, env.s) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(live, 4096, &env.managed) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(live, env.s) == MC_OK);
    PARITY_CHECK(mc_free(live, zero) == MC_OK);
    memset(&op, 0, sizeof(op));
    op.operation = MC_STREAM_MEM_OP_WAIT_VALUE_32;
    op.addr = env.mem;
    op.value = 0;
    op.flags = MC_STREAM_WAIT_VALUE_EQ;
    memset(&attr, 0, sizeof(attr));
    attr.sync_policy = 1; /* CU_SYNC_POLICY_AUTO */
    (void)v_u;
    (void)v_i;
    (void)v_ull;
    (void)v_ctx;
    (void)v_dev;

    PARITY_SECTION("cuStreamQuery/no_ctx/null") {
        rc = mc_stream_query(nullptr, nullptr);
    }

    PARITY_RESULT("cuStreamQuery/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamSynchronize/no_ctx/null") {
        rc = mc_stream_synchronize(nullptr, nullptr);
    }

    PARITY_RESULT("cuStreamSynchronize/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitEvent/no_ctx/null") {
        rc = mc_stream_wait_event(nullptr, nullptr, env.ev_a);
    }

    PARITY_RESULT("cuStreamWaitEvent/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetFlags/no_ctx/null") {
        rc = mc_stream_get_flags(nullptr, nullptr, &v_u);
    }

    PARITY_RESULT("cuStreamGetFlags/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetPriority/no_ctx/null") {
        rc = mc_stream_get_priority(nullptr, nullptr, &v_i);
    }

    PARITY_RESULT("cuStreamGetPriority/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetId/no_ctx/null") {
        rc = mc_stream_get_id(nullptr, nullptr, &v_ull);
    }

    PARITY_RESULT("cuStreamGetId/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetCtx/no_ctx/null") {
        rc = mc_stream_get_ctx(nullptr, nullptr, &v_ctx);
    }

    PARITY_RESULT("cuStreamGetCtx/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetDevice/no_ctx/null") {
        rc = mc_stream_get_device(nullptr, nullptr, &v_dev);
    }

    PARITY_RESULT("cuStreamGetDevice/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamQuery/no_ctx/legacy") {
        rc = mc_stream_query(nullptr, MC_STREAM_LEGACY);
    }

    PARITY_RESULT("cuStreamQuery/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamSynchronize/no_ctx/legacy") {
        rc = mc_stream_synchronize(nullptr, MC_STREAM_LEGACY);
    }

    PARITY_RESULT("cuStreamSynchronize/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitEvent/no_ctx/legacy") {
        rc = mc_stream_wait_event(nullptr, MC_STREAM_LEGACY, env.ev_a);
    }

    PARITY_RESULT("cuStreamWaitEvent/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetFlags/no_ctx/legacy") {
        rc = mc_stream_get_flags(nullptr, MC_STREAM_LEGACY, &v_u);
    }

    PARITY_RESULT("cuStreamGetFlags/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetPriority/no_ctx/legacy") {
        rc = mc_stream_get_priority(nullptr, MC_STREAM_LEGACY, &v_i);
    }

    PARITY_RESULT("cuStreamGetPriority/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetId/no_ctx/legacy") {
        rc = mc_stream_get_id(nullptr, MC_STREAM_LEGACY, &v_ull);
    }

    PARITY_RESULT("cuStreamGetId/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetCtx/no_ctx/legacy") {
        rc = mc_stream_get_ctx(nullptr, MC_STREAM_LEGACY, &v_ctx);
    }

    PARITY_RESULT("cuStreamGetCtx/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetDevice/no_ctx/legacy") {
        rc = mc_stream_get_device(nullptr, MC_STREAM_LEGACY, &v_dev);
    }

    PARITY_RESULT("cuStreamGetDevice/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamQuery/no_ctx/pt") {
        rc = mc_stream_query(nullptr, MC_STREAM_PER_THREAD);
    }

    PARITY_RESULT("cuStreamQuery/no_ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamSynchronize/no_ctx/pt") {
        rc = mc_stream_synchronize(nullptr, MC_STREAM_PER_THREAD);
    }

    PARITY_RESULT("cuStreamSynchronize/no_ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitEvent/no_ctx/pt") {
        rc = mc_stream_wait_event(nullptr, MC_STREAM_PER_THREAD, env.ev_a);
    }

    PARITY_RESULT("cuStreamWaitEvent/no_ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetFlags/no_ctx/pt") {
        rc = mc_stream_get_flags(nullptr, MC_STREAM_PER_THREAD, &v_u);
    }

    PARITY_RESULT("cuStreamGetFlags/no_ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetPriority/no_ctx/pt") {
        rc = mc_stream_get_priority(nullptr, MC_STREAM_PER_THREAD, &v_i);
    }

    PARITY_RESULT("cuStreamGetPriority/no_ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetId/no_ctx/pt") {
        rc = mc_stream_get_id(nullptr, MC_STREAM_PER_THREAD, &v_ull);
    }

    PARITY_RESULT("cuStreamGetId/no_ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetCtx/no_ctx/pt") {
        rc = mc_stream_get_ctx(nullptr, MC_STREAM_PER_THREAD, &v_ctx);
    }

    PARITY_RESULT("cuStreamGetCtx/no_ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetDevice/no_ctx/pt") {
        rc = mc_stream_get_device(nullptr, MC_STREAM_PER_THREAD, &v_dev);
    }

    PARITY_RESULT("cuStreamGetDevice/no_ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamQuery/ctx/null") {
        rc = mc_stream_query(live, nullptr);
    }

    PARITY_RESULT("cuStreamQuery/ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamSynchronize/ctx/null") {
        rc = mc_stream_synchronize(live, nullptr);
    }

    PARITY_RESULT("cuStreamSynchronize/ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamDestroy/ctx/null") {
        rc = mc_stream_destroy(live, nullptr);
    }

    PARITY_RESULT("cuStreamDestroy/ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamDestroy/no_ctx/null") {
        rc = mc_stream_destroy(nullptr, nullptr);
    }

    PARITY_RESULT("cuStreamDestroy/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventDestroy/ctx/null") {
        rc = mc_event_destroy(live, nullptr);
    }

    PARITY_RESULT("cuEventDestroy/ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventDestroy/no_ctx/null") {
        rc = mc_event_destroy(nullptr, nullptr);
    }

    PARITY_RESULT("cuEventDestroy/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamSynchronize/no_ctx/live") {
        rc = mc_stream_synchronize(nullptr, env.s);
    }

    PARITY_RESULT("cuStreamSynchronize/no_ctx/live", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventRecord/no_ctx/null") {
        rc = mc_event_record(nullptr, env.ev_a, nullptr);
    }

    PARITY_RESULT("cuEventRecord/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventRecord/no_ctx/legacy") {
        rc = mc_event_record(nullptr, env.ev_a, MC_STREAM_LEGACY);
    }

    PARITY_RESULT("cuEventRecord/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventRecordWithFlags/no_ctx/null") {
        rc = mc_event_record_with_flags(nullptr, env.ev_a, nullptr, 0);
    }

    PARITY_RESULT("cuEventRecordWithFlags/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAddCallback/no_ctx/null") {
        rc = mc_stream_add_callback(nullptr, nullptr, noop_cb, nullptr, 0);
    }

    PARITY_RESULT("cuStreamAddCallback/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuLaunchHostFunc/no_ctx/null") {
        rc = mc_launch_host_func(nullptr, nullptr, noop_host, nullptr);
    }

    PARITY_RESULT("cuLaunchHostFunc/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/no_ctx/null") {
        rc = mc_stream_attach_mem_async(nullptr, nullptr, env.managed, 4096,
                                        MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue32/no_ctx/null") {
        rc = mc_stream_wait_value32(nullptr, nullptr, env.mem, 0, MC_STREAM_WAIT_VALUE_EQ);
    }

    PARITY_RESULT("cuStreamWaitValue32/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWriteValue32/no_ctx/null") {
        rc = mc_stream_write_value32(nullptr, nullptr, env.mem, 0, 0);
    }

    PARITY_RESULT("cuStreamWriteValue32/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamBatchMemOp/no_ctx/null") {
        rc = mc_stream_batch_mem_op(nullptr, nullptr, 1, &op, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetAttribute/no_ctx/null") {
        rc = mc_stream_get_attribute(nullptr, nullptr, MC_STREAM_ATTR_SYNC_POLICY, &attr);
    }

    PARITY_RESULT("cuStreamGetAttribute/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamSetAttribute/no_ctx/null") {
        rc = mc_stream_set_attribute(nullptr, nullptr, MC_STREAM_ATTR_SYNC_POLICY, &attr);
    }

    PARITY_RESULT("cuStreamSetAttribute/no_ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamCopyAttributes/no_ctx/null_dst") {
        rc = mc_stream_copy_attributes(nullptr, nullptr, env.s);
    }

    PARITY_RESULT("cuStreamCopyAttributes/no_ctx/null_dst", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamCopyAttributes/no_ctx/null_src") {
        rc = mc_stream_copy_attributes(nullptr, env.s, nullptr);
    }

    PARITY_RESULT("cuStreamCopyAttributes/no_ctx/null_src", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventRecord/ctx/null_event") {
        rc = mc_event_record(live, nullptr, env.s);
    }

    PARITY_RESULT("cuEventRecord/ctx/null_event", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventRecordWithFlags/ctx/null_event") {
        rc = mc_event_record_with_flags(live, nullptr, env.s, 0);
    }

    PARITY_RESULT("cuEventRecordWithFlags/ctx/null_event", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventQuery/ctx/null") {
        rc = mc_event_query(live, nullptr);
    }

    PARITY_RESULT("cuEventQuery/ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventSynchronize/ctx/null") {
        rc = mc_event_synchronize(live, nullptr);
    }

    PARITY_RESULT("cuEventSynchronize/ctx/null", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitEvent/ctx/null_event") {
        rc = mc_stream_wait_event(live, env.s, nullptr);
    }

    PARITY_RESULT("cuStreamWaitEvent/ctx/null_event", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamCopyAttributes/ctx/null_dst") {
        rc = mc_stream_copy_attributes(live, nullptr, env.s);
    }

    PARITY_RESULT("cuStreamCopyAttributes/ctx/null_dst", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamCopyAttributes/ctx/null_src") {
        rc = mc_stream_copy_attributes(live, env.s, nullptr);
    }

    PARITY_RESULT("cuStreamCopyAttributes/ctx/null_src", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamDestroy/ctx/legacy") {
        rc = mc_stream_destroy(live, MC_STREAM_LEGACY);
    }

    PARITY_RESULT("cuStreamDestroy/ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamDestroy/ctx/pt") {
        rc = mc_stream_destroy(live, MC_STREAM_PER_THREAD);
    }

    PARITY_RESULT("cuStreamDestroy/ctx/pt", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamDestroy/no_ctx/legacy") {
        rc = mc_stream_destroy(nullptr, MC_STREAM_LEGACY);
    }

    PARITY_RESULT("cuStreamDestroy/no_ctx/legacy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamDestroy/no_ctx/pt") {
        rc = mc_stream_destroy(nullptr, MC_STREAM_PER_THREAD);
    }

    PARITY_RESULT("cuStreamDestroy/no_ctx/pt", "%s", parity_mc_status(rc));

    return 0;
}
