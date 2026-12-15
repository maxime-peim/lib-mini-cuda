/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/memcpy.h — what other files need of stream/memcpy.c besides the
 * public mc_memcpy and mc_memcpy_async.
 */
#ifndef MC_STREAM_MEMCPY_H
#define MC_STREAM_MEMCPY_H

#include <mc/mc.h>

#include <nvtypes.h>

#include <stddef.h>

typedef struct mc_channel mc_channel_t;

/* Queue a CE copy of `n` bytes between two GPU VAs on `ch` alone, outside any
 * stream, and ring it; the caller waits on the channel.  For the research
 * paths' carrier copies (experimental/carrier.c). */
mc_status_t mc__channel_copy(mc_ctx_t *ctx, mc_channel_t *ch, NvU64 dst_va, NvU64 src_va, size_t n);

#endif /* MC_STREAM_MEMCPY_H */
