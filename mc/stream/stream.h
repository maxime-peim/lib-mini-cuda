/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/stream.h — what the rest of the library needs from streams,
 * implemented by stream/stream.c.
 */
#ifndef MC_STREAM_STREAM_H
#define MC_STREAM_STREAM_H

#include "channel/channel.h"
#include "stream/props.h"

#include <mc/mc.h>

#include <stdint.h>

/* A point on a channel's timeline: reached once `ch`'s semaphore reaches
 * `payload`.  A null `ch` is a point already passed. */
typedef struct {
    const mc_channel_t *ch;
    uint32_t payload;
} mc_point_t;

/* How many waits a stream holds for its next submission, and an event keeps. */
#define MC_STREAM_OWED 8

/* A stream: a place on the context's channel pool (channel/pool.h), as
 * libcuda's is (libcuda-research cards/stream/README.md).  It takes a graphics
 * channel at its first graphics work (launches, device and managed copies,
 * inline host copies) and a copy TSG's channel at its first larger copy in
 * each direction, by the pool's pick, and shares them with other streams;
 * creating or destroying one makes no driver call.  Its work runs in order
 * across its channels: a submission first waits, on the GPU, for the stream's
 * latest one if that went to another channel (mc__stream_begin). */
struct mc_stream {
    mc_ctx_t *ctx;
    /* CU_STREAM_PER_THREAD's stream of one thread (stream/stream.c). */
    bool per_thread;
    mc_channel_t *gr;       /* null until its first graphics work */
    mc_channel_t *to_dev;   /* null until its first copy-TSG copy to the device */
    mc_channel_t *from_dev; /* null until its first copy-TSG copy from the device */
    /* Its latest submission, the point that retires it; ch null until the
     * stream submits. */
    mc_point_t last;
    /* Destroyed while its last point was pending: still linked, as a NULL-stream peer
     * (libcuda orders the NULL stream after it), and freed once that point passes. */
    bool destroyed;
    mc_stream_t *next;
    /* What the stream was made with, and kept as libcuda keeps it (stream/props.h):
     * the flags, the process-wide id, and the attribute table in props.h's
     * slots, whose priority slot holds the clamped priority.  None of it changes
     * the work submitted. */
    unsigned int flags;
    uint64_t id;
    mc_stream_attr_value_t attrs[MC_STREAM_ATTR_SLOTS];
    /* Prefetches (stream/prefetch.c): the stream's cell in the context's UVM
     * semaphore pool, null until its first prefetch, and the payload the
     * last one asked UVM to write there.  The stream has retired its
     * prefetches once the cell has reached that payload. */
    volatile uint32_t *prefetch_cell;
    uint32_t prefetch_payload;

    /* Its free-marker slot plus one, 0 until its first stream-ordered
     * allocation or free, and whether a free waits for its next submission
     * to release the slot's count (stream/mempool_marks.c). */
    uint32_t mark;
    bool mark_unsent;

    /* The points of other channels' timelines the stream has waited on
     * (mc_stream_wait_event), latest per channel: memory freed before one
     * may be reused on this stream (stream/pool.c).  A full table forgets the
     * oldest, which only loses a reuse. */
    mc_point_t waited[8];
    uint32_t waited_next;

    /* Points the stream's next submission must wait for, and its queries,
     * synchronizes and events with it: events it waited on, which
     * mc_stream_wait_event leaves here without submitting, as libcuda's
     * cuStreamWaitEvent submits nothing (libcuda-research stream/wait,
     * stream/pool_map), and frees the pool gave it under an internal
     * dependency (stream/pool.c).  mc__stream_begin acquires each. */
    mc_point_t owed[MC_STREAM_OWED];
    uint32_t n_owed;

    /* The host-function count the stream waits for: its latest host function's, or
     * the largest a waited-for event holds; 0 for none.  Its next submission acquires
     * it while hf_unacquired (stream/hostfn.c).  The completion cell is the context's. */
    uint32_t hf_payload;
    bool hf_unacquired;
};

/* The records a timed event keeps besides its latest, one per channel: a pending record
 * of another channel still writes the event's timing slot (stream/timing.c). */
#define MC_EVENT_OLDER 4

/* An event is the point of its stream's latest submission when recorded,
 * with the waits the stream still held then, which it carries without any
 * GPU work, as libcuda's does (stream/wait, lone).  Never recorded, it is
 * complete. */
struct mc_event {
    mc_ctx_t *ctx;
    mc_point_t at;
    mc_point_t waits[MC_STREAM_OWED];
    uint32_t n_waits;
    volatile const uint32_t *prefetch_cell; /* the stream's prefetches it also waits for */
    uint32_t prefetch_payload;
    uint32_t hf_payload;                    /* the host functions it also waits for (hostfn.c) */

    /* A timed event (the default; stream/timing.h): its 16-byte
     * slot, and whether a record has set `at`.  A record submits the stream's
     * waits and a timestamp, and carries no waits of its own, as libcuda's timed
     * record does (libcuda-research stream/wait, lone-timed-after-wait). */
    uint64_t ts;
    bool recorded;
    mc_point_t older[MC_EVENT_OLDER];
    uint32_t n_older;
    /* Whether the event has a timestamp slot: not with MC_EVENT_DISABLE_TIMING,
     * whose record carries the stream's waits and no GPU work. */
    bool timed;
};

/* Submit a release on the stream's latest channel, after everything queued on it, and
 * return its point in `out`: reached once the stream's work so far has run.  MC_OK, or
 * the channel's fault. */
mc_status_t mc__stream_release(mc_stream_t *s, mc_point_t *out);

/* The context a call acts in: `ctx`, or with none `stream`'s, as libcuda takes a stream call's
 * context from its stream (memory/mem_states, no_ctx).  Null when neither names one. */
mc_ctx_t *mc__stream_ctx(mc_ctx_t *ctx, const mc_stream_t *stream);

/* `stream`, or the context's default stream for NULL and MC_STREAM_LEGACY, or the
 * calling thread's per-thread stream for MC_STREAM_PER_THREAD (made here at first
 * use).  Null if the context has none (it never brought up its UVM channel), or
 * the per-thread stream cannot be made. */
mc_stream_t *mc__stream_resolve(mc_ctx_t *ctx, mc_stream_t *stream);

/* Whether `stream` is one of the special handles, which name no stream record. */
static inline bool mc__stream_special(const mc_stream_t *stream) {
    return stream == MC_STREAM_LEGACY || stream == MC_STREAM_PER_THREAD;
}

/* Whether `stream` is a real stream of another context than `ctx` (MC_EINVAL). */
bool mc__stream_foreign(const mc_ctx_t *ctx, const mc_stream_t *stream);

/* The stream's graphics channel, and its copy-TSG channel in one direction,
 * each taken from the pool at its first use; no driver call. */
mc_channel_t *mc__stream_gr(mc_stream_t *s);
mc_channel_t *mc__stream_copy(mc_stream_t *s, bool to_device);

/* The graphics channel for a kernel launch: null when the context has no
 * MC_FEAT_KERNEL_LAUNCH. */
mc_channel_t *mc__stream_compute(mc_stream_t *s);

/* The stream's position as one point, for work outside its channels that
 * must follow everything queued on it (a prefetch, a free).  Waits it still
 * holds are first submitted, as an acquire and a release on its latest
 * channel or its graphics channel.  What libcuda does in that case is not
 * measured; a stream holding no waits submits nothing.  MC_OK, or the
 * channel's fault. */
mc_status_t mc__stream_point(mc_stream_t *s, mc_point_t *out);

/* Wait for everything queued on the stream, the waits it holds and its
 * prefetches, without a synchronize's bookkeeping (the memory pool's frees
 * stay pending).  MC_OK, or the first fault met. */
mc_status_t mc__stream_wait(mc_stream_t *s);

/* MC_OK, or the fault of the stream's latest submission or of the work it
 * waits for, which never finish. */
mc_status_t mc__stream_fault_status(const mc_stream_t *s);

/* mc__channel_begin_bytes (mc__channel_begin) on one of the stream's channels, keeping the stream
 * in order: if its last submission went to the other channel and has not retired, the new one first
 * waits for it on the GPU. */
uint32_t *mc__stream_begin_bytes(mc_stream_t *s, mc_channel_t *ch, uint32_t bytes,
                                 uint32_t *out_payload);
uint32_t *mc__stream_begin(mc_stream_t *s, mc_channel_t *ch, uint32_t *out_payload);

/* The stream's next submission waits on the GPU for `ch` to reach
 * `payload`.  False if the stream already owes as many waits as it can
 * hold. */
bool mc__stream_owe(mc_stream_t *s, const mc_channel_t *ch, uint32_t payload);

/* Wait for everything the host queued: the default stream, every stream,
 * and each carrier VAS's host copy channel, which mc_memcpy_async uses
 * without a stream.  Every channel is waited on but a faulted one, which
 * runs nothing more; the first failure is returned, and the caller must then
 * not release memory that work may still use. */
mc_status_t mc__ctx_wait_idle(mc_ctx_t *ctx);

/* Make the default stream once the channel pool is up, and release it
 * and every stream.  Called by mc_init and mc_fini. */
int mc__streams_init(mc_ctx_t *ctx);
void mc__streams_fini(mc_ctx_t *ctx);

#endif /* MC_STREAM_STREAM_H */
