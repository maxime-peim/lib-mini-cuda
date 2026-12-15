/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream_states.c — libcuda-research's probes/stream/stream_states.c against libmc: every
 * stream and event function libmc maps, in each state the probe calls it in.
 *
 *   pre_init  before mc_driver_init, with a NULL context and NULL handles
 *   null_out  a context, live objects, NULL for the output pointer or value
 *   no_ctx    a NULL context and the objects of a live one: libcuda's "no current
 *             context".  Creation needs a context (MC_ECONTEXT); a call on a live
 *             handle takes the handle's context, as libcuda's does.
 *   deinit    from an atexit handler registered before mc_driver_init
 *
 * cuStreamCreate is mc_stream_create_with_priority with the non-blocking flag: libmc's
 * mc_stream_create makes a blocking stream, and the result of the state is the same.
 *
 * The probe's per-process cases run here in the main process: null_out, where libmc
 * refuses what can crash libcuda, after the live objects are made, as the probe's.  Its
 * pre_init_bogus cases (a made-up handle before cuInit, which faults libcuda) are not run:
 * a dead handle is a caller error in libmc (mc_stream.h).  They print `not run`, which the
 * cards hold.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct env {
    mc_ctx_t *ctx; /* NULL in pre_init and no_ctx */
    mc_stream_t *s;
    mc_stream_t *s2;
    mc_event_t *ev_a;
    mc_event_t *ev_b;
    mc_stream_t *victim_s;
    mc_event_t *victim_ev;
    void *mem;     /* 4 bytes of zero, for the value calls */
    void *managed; /* managed memory for mc_stream_attach_mem_async */
};

struct call {
    const char *name;
    mc_status_t (*fn)(struct env *e, bool null_out);
    bool null_out; /* the function has an output or value pointer */
};

#define O(x) (null_out ? nullptr : &(x))

static void mc_noop_cb(mc_stream_t *st, mc_status_t status, void *data) {
    (void)st;
    (void)status;
    (void)data;
}

static void mc_noop_host(void *data) {
    (void)data;
}

static mc_status_t f_cuStreamCreate(struct env *e, bool null_out) {
    mc_stream_t *t;
    return mc_stream_create_with_priority(e->ctx, MC_STREAM_NON_BLOCKING, 0, O(t));
}

static mc_status_t f_cuStreamCreateWithPriority(struct env *e, bool null_out) {
    mc_stream_t *t;
    return mc_stream_create_with_priority(e->ctx, MC_STREAM_NON_BLOCKING, 0, O(t));
}

static mc_status_t f_cuStreamDestroy(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_destroy(e->ctx, e->victim_s);
}

static mc_status_t f_cuStreamGetFlags(struct env *e, bool null_out) {
    unsigned int f;
    return mc_stream_get_flags(e->ctx, e->s, O(f));
}

static mc_status_t f_cuStreamGetPriority(struct env *e, bool null_out) {
    int p;
    return mc_stream_get_priority(e->ctx, e->s, O(p));
}

static mc_status_t f_cuStreamGetId(struct env *e, bool null_out) {
    uint64_t id;
    return mc_stream_get_id(e->ctx, e->s, O(id));
}

static mc_status_t f_cuStreamGetDevice(struct env *e, bool null_out) {
    int d;
    return mc_stream_get_device(e->ctx, e->s, O(d));
}

static mc_status_t f_cuStreamGetCtx(struct env *e, bool null_out) {
    mc_ctx_t *c;
    return mc_stream_get_ctx(e->ctx, e->s, O(c));
}

static mc_status_t f_cuStreamQuery(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_query(e->ctx, e->s);
}

static mc_status_t f_cuStreamSynchronize(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_synchronize(e->ctx, e->s);
}

static mc_status_t f_cuStreamWaitEvent(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_wait_event(e->ctx, e->s, e->ev_a);
}

static mc_status_t f_cuStreamAddCallback(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_add_callback(e->ctx, e->s, mc_noop_cb, nullptr, 0);
}

static mc_status_t f_cuLaunchHostFunc(struct env *e, bool null_out) {
    (void)null_out;
    return mc_launch_host_func(e->ctx, e->s, mc_noop_host, nullptr);
}

static mc_status_t f_cuStreamAttachMemAsync(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_attach_mem_async(e->ctx, e->s, e->managed, 4096, MC_STREAM_ATTACH_GLOBAL);
}

static mc_status_t f_cuStreamWaitValue32(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_wait_value32(e->ctx, e->s, e->mem, 0, MC_STREAM_WAIT_VALUE_EQ);
}

static mc_status_t f_cuStreamWriteValue32(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_write_value32(e->ctx, e->s, e->mem, 0, 0);
}

static mc_status_t f_cuStreamBatchMemOp(struct env *e, bool null_out) {
    mc_stream_batch_mem_op_t op;
    (void)null_out;
    memset(&op, 0, sizeof(op));
    op.operation = MC_STREAM_MEM_OP_WAIT_VALUE_32;
    op.addr = e->mem;
    op.value = 0;
    op.flags = MC_STREAM_WAIT_VALUE_EQ;
    return mc_stream_batch_mem_op(e->ctx, e->s, 1, &op, 0);
}

static mc_status_t f_cuStreamCopyAttributes(struct env *e, bool null_out) {
    (void)null_out;
    return mc_stream_copy_attributes(e->ctx, e->s2, e->s);
}

static mc_status_t f_cuStreamGetAttribute(struct env *e, bool null_out) {
    mc_stream_attr_value_t v;
    return mc_stream_get_attribute(e->ctx, e->s, MC_STREAM_ATTR_SYNC_POLICY, O(v));
}

static mc_status_t f_cuStreamSetAttribute(struct env *e, bool null_out) {
    mc_stream_attr_value_t v;
    memset(&v, 0, sizeof(v));
    v.sync_policy = 1;
    return mc_stream_set_attribute(e->ctx, e->s, MC_STREAM_ATTR_SYNC_POLICY,
                                   null_out ? nullptr : &v);
}

static mc_status_t f_cuEventCreate(struct env *e, bool null_out) {
    mc_event_t *ev;
    return mc_event_create(e->ctx, O(ev), MC_EVENT_DEFAULT);
}

static mc_status_t f_cuEventDestroy(struct env *e, bool null_out) {
    (void)null_out;
    return mc_event_destroy(e->ctx, e->victim_ev);
}

static mc_status_t f_cuEventElapsedTime(struct env *e, bool null_out) {
    float ms;
    return mc_event_elapsed_time(e->ctx, O(ms), e->ev_a, e->ev_b);
}

static mc_status_t f_cuEventQuery(struct env *e, bool null_out) {
    (void)null_out;
    return mc_event_query(e->ctx, e->ev_a);
}

static mc_status_t f_cuEventRecord(struct env *e, bool null_out) {
    (void)null_out;
    return mc_event_record(e->ctx, e->ev_a, e->s);
}

static mc_status_t f_cuEventRecordWithFlags(struct env *e, bool null_out) {
    (void)null_out;
    return mc_event_record_with_flags(e->ctx, e->ev_a, e->s, 0);
}

static mc_status_t f_cuEventSynchronize(struct env *e, bool null_out) {
    (void)null_out;
    return mc_event_synchronize(e->ctx, e->ev_a);
}

static const struct call calls[] = {
    {"cuStreamCreate", f_cuStreamCreate, true},
    {"cuStreamCreateWithPriority", f_cuStreamCreateWithPriority, true},
    {"cuStreamDestroy", f_cuStreamDestroy, false},
    {"cuStreamGetFlags", f_cuStreamGetFlags, true},
    {"cuStreamGetPriority", f_cuStreamGetPriority, true},
    {"cuStreamGetId", f_cuStreamGetId, true},
    {"cuStreamGetDevice", f_cuStreamGetDevice, true},
    {"cuStreamGetCtx", f_cuStreamGetCtx, true},
    {"cuStreamQuery", f_cuStreamQuery, false},
    {"cuStreamSynchronize", f_cuStreamSynchronize, false},
    {"cuStreamWaitEvent", f_cuStreamWaitEvent, false},
    {"cuStreamAddCallback", f_cuStreamAddCallback, false},
    {"cuLaunchHostFunc", f_cuLaunchHostFunc, false},
    {"cuStreamAttachMemAsync", f_cuStreamAttachMemAsync, false},
    {"cuStreamWaitValue32", f_cuStreamWaitValue32, false},
    {"cuStreamWriteValue32", f_cuStreamWriteValue32, false},
    {"cuStreamBatchMemOp", f_cuStreamBatchMemOp, false},
    {"cuStreamCopyAttributes", f_cuStreamCopyAttributes, false},
    {"cuStreamGetAttribute", f_cuStreamGetAttribute, true},
    {"cuStreamSetAttribute", f_cuStreamSetAttribute, true},
    {"cuEventCreate", f_cuEventCreate, true},
    {"cuEventDestroy", f_cuEventDestroy, false},
    {"cuEventElapsedTime", f_cuEventElapsedTime, true},
    {"cuEventQuery", f_cuEventQuery, false},
    {"cuEventRecord", f_cuEventRecord, false},
    {"cuEventRecordWithFlags", f_cuEventRecordWithFlags, false},
    {"cuEventSynchronize", f_cuEventSynchronize, false},
};

#define NCALLS (sizeof(calls) / sizeof(calls[0]))

static struct env env;
static mc_ctx_t *live;

enum state {
    PRE_INIT,
    NULL_OUT,
    NO_CTX,
    DEINIT
};

static const char *state_name(enum state state) {
    switch (state) {
    case PRE_INIT:
        return "pre_init";
    case NULL_OUT:
        return "null_out";
    case NO_CTX:
        return "no_ctx";
    default:
        return "deinit";
    }
}

static void run(enum state state) {
    for (size_t i = 0; i < NCALLS; i++) {
        const struct call *c = &calls[i];
        char label[160];
        mc_status_t rc = MC_OK;

        if (state == NULL_OUT && !c->null_out) {
            continue;
        }

        snprintf(label, sizeof(label), "%s/state/%s", c->name, state_name(state));
        PARITY_SECTION(label) {
            rc = c->fn(&env, state == NULL_OUT);
        }

        /* The probe prints a status by number after libcuda's teardown, where cuGetErrorName
         * names nothing. */
        if (state == DEINIT) {
            PARITY_RESULT(label, "unnamed %d", (int)rc);
        } else {
            PARITY_RESULT(label, "%s", parity_mc_status(rc));
        }
    }
}

/* Objects for the calls that free their argument, made in the live context. */
static void victims(void) {
    PARITY_CHECK(mc_stream_create_with_priority(live, MC_STREAM_NON_BLOCKING, 0, &env.victim_s) ==
                 MC_OK);
    PARITY_CHECK(mc_event_create(live, &env.victim_ev, MC_EVENT_DEFAULT) == MC_OK);
}

static void at_exit(void) {
    env.ctx = live;
    run(DEINIT);
    fflush(stdout);
}

int main(void) {
    void *zero;

    /* Before mc_driver_init every handle is NULL. */
    memset(&env, 0, sizeof(env));
    PARITY_CHECK(atexit(at_exit) == 0);
    run(PRE_INIT);
    /* pre_init_bogus: not run (see above); the cards hold `not run`. */
    PARITY_RESULT("cuStreamDestroy/state/pre_init_bogus", "not run");
    PARITY_RESULT("cuEventDestroy/state/pre_init_bogus", "not run");
    PARITY_RESULT("cuEventElapsedTime/state/pre_init_bogus", "not run");
    PARITY_RESULT("cuEventQuery/state/pre_init_bogus", "not run");
    PARITY_RESULT("cuEventSynchronize/state/pre_init_bogus", "not run");

    PARITY_CHECK(parity_mc_init(&live) == MC_OK);
    env.ctx = live;
    PARITY_CHECK(mc_stream_create_with_priority(live, MC_STREAM_NON_BLOCKING, 0, &env.s) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(live, MC_STREAM_NON_BLOCKING, 0, &env.s2) == MC_OK);
    PARITY_CHECK(mc_event_create(live, &env.ev_a, MC_EVENT_DEFAULT) == MC_OK);
    PARITY_CHECK(mc_event_create(live, &env.ev_b, MC_EVENT_DEFAULT) == MC_OK);
    PARITY_CHECK(mc_event_record(live, env.ev_a, env.s) == MC_OK);
    PARITY_CHECK(mc_event_record(live, env.ev_b, env.s) == MC_OK);
    PARITY_CHECK(mc_malloc_device(live, 4, &env.mem) == MC_OK);
    /* Zeroed by a copy, as the probe's cuMemcpyHtoD: a semaphore write here would map the cell's
     * UVM pair before the no_ctx section, which is where libcuda maps it. */
    PARITY_CHECK(mc_malloc_host(live, 4, &zero) == MC_OK);
    *(uint32_t *)zero = 0;
    PARITY_CHECK(mc_memcpy_async(live, env.mem, zero, 4, env.s) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(live, 4096, &env.managed) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(live, env.s) == MC_OK);
    PARITY_CHECK(mc_free(live, zero) == MC_OK);

    run(NULL_OUT);

    victims();
    env.ctx = nullptr;
    run(NO_CTX);

    /* deinit: at exit, with fresh victims and the context live again. */
    env.ctx = live;
    victims();
    return 0;
}
