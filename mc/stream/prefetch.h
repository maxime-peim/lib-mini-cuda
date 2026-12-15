/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/prefetch.h — what streams and the context need from
 * mc_mem_prefetch, implemented by stream/prefetch.c.
 */
#ifndef MC_STREAM_PREFETCH_H
#define MC_STREAM_PREFETCH_H

#include "context/context.h"

#include <mc/mc.h>

#include <stdint.h>

/* The context's prefetcher and its semaphore pool, made once: by mc_init, as
 * libcuda makes its pool with the context, or by the first prefetch if that
 * failed.  nullptr when the pool cannot be made. */
mc_prefetcher_t *mc__prefetch_init(mc_ctx_t *ctx);

/* A fresh cell of the semaphore pool for another object of the context (host functions,
 * stream/hostfn.c), which nothing else writes; null when the pool cannot give one. */
volatile uint32_t *mc__prefetch_take_cell(mc_ctx_t *ctx);

/* Whether a stream's cell has reached `payload`: every prefetch given before
 * it has completed.  True for no cell.  wait_for blocks until it has. */
bool mc__prefetch_done(volatile const uint32_t *cell, uint32_t payload);
void mc__prefetch_wait_for(volatile const uint32_t *cell, uint32_t payload);

/* The stream's batches: MC_OK once every one it was given has completed,
 * MC_ENOTREADY before; wait blocks until then. */
mc_status_t mc__prefetch_query(const mc_stream_t *s);
void mc__prefetch_wait(const mc_stream_t *s);

/* `s` is being destroyed: its queued batches run without it, and a stream
 * made later at the same address does not wait for them. */
void mc__prefetch_forget(mc_ctx_t *ctx, const mc_stream_t *s);

/* Stop the prefetch worker, once it has made every prefetch queued, and
 * release the semaphore pool.  Called by mc_fini, before the streams go. */
void mc__prefetch_fini(mc_ctx_t *ctx);

#endif /* MC_STREAM_PREFETCH_H */
