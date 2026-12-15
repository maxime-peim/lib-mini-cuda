/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/hostfn.h — what streams, events and the allocator need from host
 * functions and callbacks, implemented by stream/hostfn.c.
 */
#ifndef MC_STREAM_HOSTFN_H
#define MC_STREAM_HOSTFN_H

#include "context/context.h"

#include <mc/mc.h>

#include <stdint.h>

/* The context's completion cell for host functions and callbacks: a UVM
 * semaphore cell, written by the worker with the count of functions it has
 * finished.  Null until the context's first launch. */
volatile uint32_t *mc__hostfn_cell(const mc_ctx_t *ctx);

/* Whether the count `payload` has been reached: every host function up to it
 * has returned.  Payload 0 (none) is reached.  wait blocks until it is.  On the
 * context's worker, a count the worker has not yet produced is MC_ENOT_PERMITTED
 * instead: the wait could never end. */
bool mc__hostfn_done(const mc_ctx_t *ctx, uint32_t payload);
mc_status_t mc__hostfn_wait(const mc_ctx_t *ctx, uint32_t payload);

/* Stop the worker once it has run every function queued, and join it.  Called
 * by the context teardown, before the streams and channels go. */
void mc__hostfn_fini(mc_ctx_t *ctx);

#endif /* MC_STREAM_HOSTFN_H */
