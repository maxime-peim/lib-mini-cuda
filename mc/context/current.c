/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * context/current.c — the calling thread's current-context stack, libcuda's
 * cuCtxGetCurrent, cuCtxSetCurrent, cuCtxPushCurrent and cuCtxPopCurrent
 * (libcuda-research cards/init/cuCtxStack.md, init/ctx_stack).
 *
 * Each thread has its own stack.  Its entries are contexts the caller pushed or set,
 * and the context mc_init_ex built, which it pushes as libcuda's cuCtxCreate does.  A
 * host function or callback is refused by mc_ctx_get_current, as libcuda refuses it
 * (stream/hostfn.c).  Its other calls act on that thread's own stack: libcuda's answer
 * there is not measured (cards/init/cuCtxStack.md).
 */

#include "context/context.h"

#include <mc/mc_device.h>

#include <stdlib.h>

static thread_local mc_ctx_t **stack;
static thread_local size_t depth;
static thread_local size_t capacity;

static mc_status_t stack_push(mc_ctx_t *ctx) {
    if (depth == capacity) {
        size_t cap = capacity != 0 ? capacity * 2 : 8;
        mc_ctx_t **grown = realloc(stack, cap * sizeof(*grown));
        if (grown == nullptr) {
            return MC_EALLOC;
        }

        stack = grown;
        capacity = cap;
    }

    stack[depth++] = ctx;
    return MC_OK;
}

/* Each call checks the process state first, before its arguments, as libcuda's
 * (init/ctx_stack: cuCtxPushCurrent(NULL) before cuInit is NOT_INITIALIZED). */
mc_status_t mc_ctx_get_current(mc_ctx_t **out_ctx) {
    MC_PROCESS_GUARD();

    if (out_ctx == nullptr) {
        return MC_EINVAL;
    }

    if (mc__ctx_on_any_worker()) {
        return MC_ENOT_PERMITTED;
    }

    *out_ctx = depth != 0 ? stack[depth - 1] : nullptr;
    return MC_OK;
}

/* NULL pops the top, and is a no-op on an empty stack, as libcuda's NULL does. */
mc_status_t mc_ctx_set_current(mc_ctx_t *ctx) {
    MC_PROCESS_GUARD();

    if (depth == 0) {
        return ctx != nullptr ? stack_push(ctx) : MC_OK;
    }

    if (ctx == nullptr) {
        depth--;
    } else {
        stack[depth - 1] = ctx;
    }

    return MC_OK;
}

mc_status_t mc_ctx_push_current(mc_ctx_t *ctx) {
    MC_PROCESS_GUARD();

    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    return stack_push(ctx);
}

/* MC_ECONTEXT on an empty stack, `*out_ctx` left as it was; a NULL `out_ctx` still
 * pops, as libcuda's cuCtxPopCurrent(NULL) does (init/ctx_stack). */
mc_status_t mc_ctx_pop_current(mc_ctx_t **out_ctx) {
    MC_PROCESS_GUARD();

    if (depth == 0) {
        return MC_ECONTEXT;
    }

    depth--;
    if (out_ctx != nullptr) {
        *out_ctx = stack[depth];
    }

    return MC_OK;
}

/* mc_fini of `ctx` pops it when it is the calling thread's top, as libcuda's cuCtxDestroy;
 * an entry under the top, or on another thread's stack, stays, as libcuda's does: a later
 * pop returns the destroyed handle (init/ctx_stack, destroy_under).  libmc never
 * dereferences a stack entry: the stack holds pointers that are compared, returned and
 * dropped, so a dangling entry is handed back to the caller and nothing else.  Keep it that
 * way: a later change that reads through an entry must validate it first. */
void mc__ctx_pop_if_current(const mc_ctx_t *ctx) {
    if (depth != 0 && stack[depth - 1] == ctx) {
        depth--;
    }
}
