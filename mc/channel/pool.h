/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/pool.h — the context's channel pool, implemented by
 * channel/pool.c and built by context/context.c.
 *
 * libcuda makes every channel a context will use when the context is created
 * (libcuda-research cards/init/cuCtxCreate.md): a graphics TSG of
 * MC_POOL_GR_CHANNELS channels, each with a compute and a copy object, in one
 * context share, then a copy-only TSG of MC_POOL_COPY_CHANNELS channels per
 * asynchronous copy engine.  Streams are bound to these channels rather than
 * given channels of their own.  Every channel's GPFIFO and USERD are a slot of
 * one vidmem block, its pushbuffer and semaphore a slice of two sysmem blocks.
 */
#ifndef MC_CHANNEL_POOL_H
#define MC_CHANNEL_POOL_H

#include "channel/channel.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <stdint.h>

/* measured: A2 615.71.09; varies with the libcuda release.  H100 PCIe 615.71.09 agrees.
 * Eight graphics channels, four per copy TSG, each ring 0x400 entries. */
#define MC_POOL_GR_CHANNELS 8
#define MC_POOL_COPY_CHANNELS 4
#define MC_POOL_GPFIFO_ENTRIES 1024u

/* measured: A2 615.71.09; varies with the libcuda release.  H100 PCIe 615.71.09 agrees.
 * Channel k's ring is at 0x3000 * k in the block and its USERD 0x2000 past it. */
#define MC_POOL_SLOT_BYTES 0x3000u
#define MC_POOL_USERD_OFFSET 0x2000u

static_assert(MC_POOL_GPFIFO_ENTRIES * 8u <= MC_POOL_USERD_OFFSET,
              "a pool channel's ring runs into its USERD");

typedef struct mc_pool {
    /* The graphics TSG, its context share and its channels' copy objects
     * (the compute object is the channel's h_engine). */
    NvHandle h_gr_tsg;
    NvHandle h_share;
    NvHandle h_gr_copy[MC_POOL_GR_CHANNELS];

    /* One copy TSG per asynchronous copy engine (ctx->lce), in order. */
    NvHandle *h_copy_tsg;
    int copy_tsgs;

    /* Every channel's GPFIFO and USERD (vidmem, BAR1-mapped), pushbuffer
     * (write-combined sysmem) and semaphore (cached sysmem), each block at
     * CPU VA == GPU VA. */
    NvHandle h_slots_mem;
    uint8_t *slots;
    bool slots_mapped;
    NvHandle h_pb_mem;
    uint8_t *pb;
    NvU64 pb_bytes;
    bool pb_mapped;
    NvHandle h_sema_mem;
    uint8_t *sema;
    bool sema_mapped;

    /* The VA every graphics channel registers with UVM for its TSG's GR
     * context buffers, as large as RM says they are. */
    uint8_t *ctx_window;
    NvU64 ctx_window_bytes;
    NvU64 ctx_buffer_bytes;

    /* The graphics channels, then each copy TSG's, in slot order; `count`
     * have been brought up. */
    mc_channel_t *ch;
    int count;

    /* For the pick (mc__pool_pick_*): when each channel last received a
     * stream's work, as a count of those submissions (the tick), and the
     * runqueue of the latest one on a graphics channel. */
    uint64_t *used;
    uint64_t tick;
    int gr_runqueue;
} mc_pool_t;

/* Graphics channel `i`, and channel `i` of copy TSG `tsg`. */
static inline mc_channel_t *mc__pool_gr(mc_pool_t *pool, int i) {
    return &pool->ch[i];
}

static inline mc_channel_t *mc__pool_copy(mc_pool_t *pool, int tsg, int i) {
    return &pool->ch[MC_POOL_GR_CHANNELS + tsg * MC_POOL_COPY_CHANNELS + i];
}

/* Which pool channel a stream takes, at its first work of each kind, as
 * libcuda picks (libcuda-research cards/stream/README.md, stream/pool_pick,
 * NVIDIA A2, 615.71.09): a graphics channel on the runqueue the latest
 * graphics submission did not use (channels alternate runqueues by index),
 * the one there that last received work longest ago, lowest index first; a
 * copy TSG's channel, the one that last received work longest ago.  Channel
 * 0 of each, the default stream's, counts as used by the context's creation.
 * mc__pool_used records a submission on `ch` (any channel; only the pool's
 * count). */
/* The pick's state for a pool of `copy_tsgs` copy TSGs, as the context's
 * creation leaves it.  Returns 0, or -1 when out of memory. */
int mc__pool_pick_init(mc_pool_t *pool, int copy_tsgs);
mc_channel_t *mc__pool_pick_gr(mc_pool_t *pool);
mc_channel_t *mc__pool_pick_copy(mc_pool_t *pool, int tsg);
void mc__pool_used(mc_pool_t *pool, const mc_channel_t *ch);

/* The copy TSG a host copy in that direction runs on: the first to the
 * device, the last from it.  On the A2's two copy TSGs that is libcuda's
 * placement (TSG B to the device, TSG C from it, stream/pool_map).  Not
 * measured on a pool with another number of copy TSGs (Hopper's is not
 * decoded): this is the user's interim choice, to measure on the next H100
 * run. */
int mc__pool_copy_tsg(const mc_pool_t *pool, bool to_device);

/* Build the pool in ctx->pool, in libcuda's order, once the UVM VA space is up.
 * Returns 0, or -1 with whatever was made left for mc__pool_fini. */
int mc__pool_init(mc_ctx_t *ctx);

/* Drain the pool's channels and free it.  Safe on a partly built pool. */
void mc__pool_fini(mc_ctx_t *ctx);

#endif /* MC_CHANNEL_POOL_H */
