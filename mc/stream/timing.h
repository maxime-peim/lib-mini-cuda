/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/timing.h — the timing records of events: 16-byte slots in the
 * context's timing block, into which an event's record writes the GPU timer.
 * Implemented by stream/timing.c.
 */
#ifndef MC_STREAM_TIMING_H
#define MC_STREAM_TIMING_H

#include "context/context.h"
#include "stream/stream.h"

#include <stdint.h>

/* Make the timing block (stream/timing.c) at the first timed event, not at mc_init, as
 * libcuda's own calls are.  Later calls return at once.  Non-zero when it cannot be
 * made; the event then fails to create. */
int mc__timing_init(mc_ctx_t *ctx);

/* A slot for an event, its GPU VA (the CPU's), or 0 when none is free.  The
 * slot's timestamp is at +8, as NvGpuSemaphore lays it out. */
uint64_t mc__timing_slot_alloc(mc_ctx_t *ctx);

/* Give back a slot.  `pending` are the points of the event's records that still write the
 * slot (one per channel, see MC_EVENT_OLDER): the slot is held until every one retires, so
 * that no other event's record can reuse it.  No point not yet retired frees it now. */
void mc__timing_slot_free(mc_ctx_t *ctx, uint64_t slot, const mc_point_t *pending, uint32_t n);

/* Release the timing block.  Called by mc_fini, after the streams are waited for. */
void mc__timing_fini(mc_ctx_t *ctx);

/* The unit tests' timing block (they have no GPU): TIMING_BYTES of host memory at
 * `base`, which the test writes the timestamps into.  No driver call; fini frees
 * only the bookkeeping. */
void mc__timing_attach_host(mc_ctx_t *ctx, void *base);

#endif /* MC_STREAM_TIMING_H */
