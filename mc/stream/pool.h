/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/pool.h — the stream half of stream-ordered memory that streams and the
 * context call: a stream's synchronize and its exit, which decide which of a
 * pool's frees are free to every stream.  Implemented by stream/pool.c.
 */
#ifndef MC_STREAM_POOL_H
#define MC_STREAM_POOL_H

#include <mc/mc.h>

/* Stream `s` was synchronized: its frees become free to every stream, and
 * free chunks above the release threshold go back to RM, as libcuda releases
 * them at cuStreamSynchronize.  Other streams' frees wait for their own. */
void mc__mempool_synchronized(mc_ctx_t *ctx, const mc_stream_t *s);

/* A stream is going, its work retired: its frees become free to every stream
 * and no other stream remembers waiting on its channels. */
void mc__mempool_stream_gone(mc_ctx_t *ctx, const mc_stream_t *s);

#endif /* MC_STREAM_POOL_H */
