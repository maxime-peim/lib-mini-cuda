/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/mempool_marks.h — the free markers of stream-ordered memory: each
 * stream's slot in the context's marker block, through which its GPU work
 * reports how many of its frees have run.  Implemented by stream/mempool_marks.c.
 */
#ifndef MC_STREAM_MEMPOOL_MARKS_H
#define MC_STREAM_MEMPOOL_MARKS_H

#include "channel/channel.h"
#include "context/context.h"

#include <mc/mc.h>

#include <stdint.h>

/* Give `s` its marker slot, making the marker block on the first call.  False
 * when the block cannot be made or every slot is taken; the caller fails its
 * allocation or free. */
bool mc__mempool_mark_stream(mc_ctx_t *ctx, mc_stream_t *s);

/* Count one free on `s`'s slot, which `s`'s next submission releases.  `s`
 * must hold a slot (mc__mempool_mark_stream). */
void mc__mempool_mark_free(mc_ctx_t *ctx, mc_stream_t *s);

/* Write to `pb` the release of `s`'s free count to its slot when a free has
 * come since its last submission, as libcuda's next work on the stream does;
 * returns the pointer past the methods it wrote. */
uint32_t *mc__mempool_write_marks(mc_stream_t *s, const mc_channel_t *ch, uint32_t *pb);

/* `s` is going: its slot goes back to the spare list for the next stream. */
void mc__mempool_marks_retire(mc_ctx_t *ctx, const mc_stream_t *s);

/* Release the marker block, if it was made.  Called by mc_fini after
 * mc__mempool_fini, which frees the pools that count on it. */
void mc__mempool_marks_fini(mc_ctx_t *ctx);

#endif /* MC_STREAM_MEMPOOL_MARKS_H */
