/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Streams, events and the asynchronous copy: ordered GPU work, and the points
 * in it that other streams can wait for.
 */
#ifndef MC_STREAM_H
#define MC_STREAM_H

#include <mc/mc_types.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Streams and events ───────────────────────────────────────────────────
 *
 * A NULL ctx on a call that names a stream or event takes that handle's context, as libcuda's
 * calls take the handle's without a current context (libcuda-research stream/stream_states).
 * Creation needs a context: a NULL one is MC_ECONTEXT.  A NULL ctx with no handle to name a
 * context (the NULL, MC_STREAM_LEGACY or MC_STREAM_PER_THREAD stream) is MC_ECONTEXT too, as
 * libcuda's INVALID_CONTEXT for those streams with no current context (stream/null_handles).
 *
 * A stream is an ordered queue of GPU work: what is queued on one stream runs
 * in order, and work on different streams may run concurrently.  Streams run
 * on the context's fixed pool of channels, as libcuda's do: each takes a
 * graphics channel and a copy channel per direction at its first work of each
 * kind, shared with other streams once there are more than eight graphics or
 * four copy channels a direction, so creating or destroying a stream makes no
 * driver call.  With two copy engines or more, copies to and from the device
 * run on different ones, so an H2D copy on one stream and a D2H copy on
 * another overlap.
 *
 * A NULL stream is the context's default stream, the one mc_memcpy uses.  Work
 * on it and on a blocking stream (flags 0, which mc_stream_create makes) is
 * ordered with each other both ways: a submission waits on the GPU for the
 * other stream's pending work, and a non-blocking stream is ordered with neither.
 * Two blocking streams are not ordered with each other.  MC_STREAM_LEGACY is the
 * NULL stream, and MC_STREAM_PER_THREAD is the calling thread's own stream on
 * the context: ordered with the NULL stream as a blocking stream is, not with
 * the blocking or non-blocking ones, nor with another thread's per-thread stream.
 *
 * A GPU fault (an illegal address, a trap) poisons the context, as libcuda's
 * does: every later call on it returns the fault, and only mc_fini is left.
 *
 * Work queued on a stream must only name mc_malloc_* and mc_host_register
 * memory; carrier memory (mc_experimental.h) moves with mc_carrier_memcpy.
 *
 * Every call takes the context first.  A stream or event of another context is
 * MC_EINVAL, mc_event_destroy included.
 *
 * Up to 255 submissions may be in flight per channel; queueing more waits for
 * the oldest to retire.  mc_free waits for the context's queued work, except
 * for a pool piece (see mc_free).  Destroying a stream does not
 * wait for its work, which still runs; an event recorded on it stays valid. */

/* Create a blocking stream on `ctx` (flags 0, as cuStreamCreate): it is ordered with the
 * NULL stream, see above.  MC_EINVAL for a null argument. */
MC_API mc_status_t mc_stream_create(mc_ctx_t *ctx, mc_stream_t **out_stream);

/* Stream flags, priorities and attributes (as cuStreamCreateWithPriority and
 * the stream attribute calls).  A stream's priority is clamped to the range
 * [MC_STREAM_PRIORITY_GREATEST, MC_STREAM_PRIORITY_LEAST], 0 being the least
 * and the default; it is kept and reported, and does not change the work the
 * stream submits, as libcuda's does not.  The flags are MC_STREAM_NON_BLOCKING
 * or 0; any other bit is MC_EINVAL.  A NULL stream names the default stream.
 * Every call here takes the context first; a stream of another context, or a
 * NULL output or value pointer, is MC_EINVAL. */
#define MC_STREAM_NON_BLOCKING 0x1u

/* The special stream handles, as libcuda's CU_STREAM_LEGACY and
 * CU_STREAM_PER_THREAD (the same values).  Accepted wherever a stream is, except
 * mc_stream_destroy (MC_EINVAL: a handle names no stream to destroy; libcuda's
 * answer is unmeasured).  The per-thread stream is made at the calling thread's
 * first use of the context, with flags 0 and priority 0, and lives until the context
 * is destroyed.  It does not lift the rule that a context takes one call at a time
 * (mc.h): a thread's per-thread stream is still a stream of that one context. */
#define MC_STREAM_LEGACY ((mc_stream_t *)0x1)
#define MC_STREAM_PER_THREAD ((mc_stream_t *)0x2)
/* measured: A2 615.71.09; varies with the board and the driver release (libcuda's range) */
#define MC_STREAM_PRIORITY_GREATEST (-5)
#define MC_STREAM_PRIORITY_LEAST 0

typedef enum {
    MC_STREAM_ATTR_ACCESS_POLICY_WINDOW = 1,
    MC_STREAM_ATTR_SYNC_POLICY = 3,
    MC_STREAM_ATTR_PRIORITY = 8,
    MC_STREAM_ATTR_MEM_SYNC_DOMAIN = 10,
} mc_stream_attr_t;

typedef enum {
    MC_ACCESS_PROPERTY_NORMAL = 0,
    MC_ACCESS_PROPERTY_STREAMING = 1,
    MC_ACCESS_PROPERTY_PERSISTING = 2,
} mc_access_property_t;

typedef struct {
    void *base;
    size_t num_bytes;
    float hit_ratio;
    mc_access_property_t hit_prop;
    mc_access_property_t miss_prop;
} mc_access_policy_window_t;

/* The value of one attribute: the member named by its ID. */
typedef union {
    mc_access_policy_window_t access_policy_window; /* MC_STREAM_ATTR_ACCESS_POLICY_WINDOW */
    int sync_policy;                                /* MC_STREAM_ATTR_SYNC_POLICY */
    int priority;                                   /* MC_STREAM_ATTR_PRIORITY */
    int mem_sync_domain;                            /* MC_STREAM_ATTR_MEM_SYNC_DOMAIN */
} mc_stream_attr_value_t;

/* Create a stream with `flags` (MC_STREAM_NON_BLOCKING or 0) and `priority`,
 * clamped to the range above.  MC_EINVAL for a null argument or an invalid
 * flag. */
MC_API mc_status_t mc_stream_create_with_priority(mc_ctx_t *ctx, unsigned int flags, int priority,
                                                  mc_stream_t **out_stream);

/* The flags, priority, id, device ordinal and context `stream` was made with. */
MC_API mc_status_t mc_stream_get_flags(mc_ctx_t *ctx, mc_stream_t *stream, unsigned int *out_flags);
MC_API mc_status_t mc_stream_get_priority(mc_ctx_t *ctx, mc_stream_t *stream, int *out_priority);

/* The id is unique to the stream within the process: ids are not libcuda's
 * numbers, which count streams libcuda makes for itself. */
MC_API mc_status_t mc_stream_get_id(mc_ctx_t *ctx, mc_stream_t *stream, uint64_t *out_id);
MC_API mc_status_t mc_stream_get_device(mc_ctx_t *ctx, mc_stream_t *stream, int *out_ordinal);
MC_API mc_status_t mc_stream_get_ctx(mc_ctx_t *ctx, mc_stream_t *stream, mc_ctx_t **out_ctx);

/* Set or read attribute `attr` of `stream`.  Priority is clamped as at
 * creation.  The access policy window, the synchronization policy and the
 * memory sync domain are stored and read back as set.  MC_EINVAL for an
 * attribute that is not one of the four above (a launch-only one included). */
MC_API mc_status_t mc_stream_set_attribute(mc_ctx_t *ctx, mc_stream_t *stream,
                                           mc_stream_attr_t attr,
                                           const mc_stream_attr_value_t *value);
MC_API mc_status_t mc_stream_get_attribute(mc_ctx_t *ctx, mc_stream_t *stream,
                                           mc_stream_attr_t attr,
                                           mc_stream_attr_value_t *out_value);

/* Copy every attribute of `src` to `dst`, both of `ctx`. */
MC_API mc_status_t mc_stream_copy_attributes(mc_ctx_t *ctx, mc_stream_t *dst, mc_stream_t *src);

/* Destroy `stream` without waiting for its work, as libcuda's destroy: what it
 * queued still runs, events recorded on it still complete, and its pending
 * frees are released once they have run.  A NULL stream is MC_EHANDLE, as are
 * MC_STREAM_LEGACY and MC_STREAM_PER_THREAD with a context (with none, MC_ECONTEXT),
 * as libcuda's (stream/null_handles).  MC_EINVAL for a stream of another
 * context.  The handle is dead afterwards:
 * passing it to any call is a caller error that libmc does not detect, as
 * libcuda crashes on it. */
MC_API mc_status_t mc_stream_destroy(mc_ctx_t *ctx, mc_stream_t *stream);

/* Wait until everything queued on the stream has finished, then give the pool's
 * free chunks back as libcuda's synchronize does.  There is no timeout.
 * MC_EINVAL for a stream of another context; MC_EINTERNAL when the
 * context has no default stream; MC_EILLEGAL_ADDRESS or MC_ELAUNCH_FAILED if a
 * channel faults during the wait. */
MC_API mc_status_t mc_stream_synchronize(mc_ctx_t *ctx, mc_stream_t *stream);

/* MC_OK when everything queued has finished, MC_ENOTREADY when work or a prefetch
 * is still pending, MC_EILLEGAL_ADDRESS or MC_ELAUNCH_FAILED if a channel faulted.
 * The argument errors are as for mc_stream_synchronize. */
MC_API mc_status_t mc_stream_query(mc_ctx_t *ctx, mc_stream_t *stream);

/* Queue a host-authored copy on `stream` and return once it is published, without
 * waiting.  A copy between two host buffers is the exception: the CPU makes it once
 * the stream's earlier work is done, and the call returns after it.  Same pointer rules and
 * statuses as mc_memcpy, plus MC_EINVAL for a stream of another context or a stream copy whose
 * source is not UVM, and MC_EILLEGAL_ADDRESS or MC_ELAUNCH_FAILED when the ring wait fails.  The
 * buffers must stay allocated, and the source unmodified, until the copy has finished. */
MC_API mc_status_t mc_memcpy_async(mc_ctx_t *ctx, const void *dst, const void *src, size_t n,
                                   mc_stream_t *stream);

/* An event marks a point in a stream.  It completes when everything queued on
 * that stream before it was recorded has finished.  An event never recorded
 * counts as complete. */

/* The creation flags, as CUevent_flags.  BLOCKING_SYNC is accepted and waits as
 * the default does (a gap: libcuda's waiter sleeps).  DISABLE_TIMING makes an event
 * with no timestamp: its record does no GPU work, and cuEventElapsedTime refuses
 * it (MC_EHANDLE).  INTERPROCESS without DISABLE_TIMING is MC_EINVAL, as
 * libcuda's; with it, MC_EUNSUPPORTED: libmc has no IPC.  Any other
 * bit is MC_EINVAL, as libcuda's (stream/event, cuEventCreate/unknown_flag). */
#define MC_EVENT_DEFAULT 0x0u
#define MC_EVENT_BLOCKING_SYNC 0x1u
#define MC_EVENT_DISABLE_TIMING 0x2u
#define MC_EVENT_INTERPROCESS 0x4u

/* Create an event on `ctx` with `flags`.  MC_EINVAL for a null argument. */
MC_API mc_status_t mc_event_create(mc_ctx_t *ctx, mc_event_t **out_event, unsigned int flags);

/* Free `event`.  MC_EHANDLE for a NULL event, as cuEventDestroy
 * (stream/event).  MC_EINVAL for an event of another context, which is left alone. */
MC_API mc_status_t mc_event_destroy(mc_ctx_t *ctx, mc_event_t *event);

/* Record `event` at the current end of `stream` (NULL: the default stream).
 * MC_EHANDLE for a NULL event or an event or stream of another context, as libcuda's
 * INVALID_HANDLE (stream/null_handles, stream/stream_claims). */
MC_API mc_status_t mc_event_record(mc_ctx_t *ctx, mc_event_t *event, mc_stream_t *stream);

/* MC_OK when the event has completed, MC_ENOTREADY otherwise.  An event completes
 * once the work before it has, and, as libcuda's, the prefetches before it on its
 * stream.  MC_OK for an event never recorded; MC_EILLEGAL_ADDRESS or
 * MC_ELAUNCH_FAILED if its channel faulted.  MC_EHANDLE for a NULL event, before any other
 * check, as libcuda's; MC_EINVAL for an event of another context. */
MC_API mc_status_t mc_event_query(mc_ctx_t *ctx, mc_event_t *event);

/* Wait until the event has completed, then return the wait's status.  MC_EHANDLE
 * for a NULL event, before any other check, as libcuda's; MC_EINVAL for an event of
 * another context. */
MC_API mc_status_t mc_event_synchronize(mc_ctx_t *ctx, mc_event_t *event);

/* Make work queued on `stream` after this call wait, on the GPU, for `event`.
 * The host does not block, unless the stream's ring is full: then it waits for
 * room.  MC_EHANDLE for a NULL event; MC_EINVAL for an event of another context;
 * MC_EINTERNAL when the context has no default stream; MC_EILLEGAL_ADDRESS or
 * MC_ELAUNCH_FAILED when the ring wait fails; otherwise the publish's status. */
MC_API mc_status_t mc_stream_wait_event(mc_ctx_t *ctx, mc_stream_t *stream, mc_event_t *event);

/* ── Host functions and callbacks ──────────────────────────────────────────
 *
 * mc_launch_host_func queues `fn(user_data)` in `stream`: it runs after the work queued
 * before it, on the context's worker thread (never the caller's), and the stream's later
 * work waits for it to return.  Functions on one context run one at a time, in the order
 * they were queued, whichever stream they are in.  A NULL `fn` is accepted and runs
 * nothing.  The worker starts at the context's first launch and is joined at mc_fini.
 * Inside a function, these calls return MC_ENOT_PERMITTED: any allocation (mc_malloc_device,
 * mc_malloc_pitch, mc_malloc_host, mc_malloc_host_wc, mc_malloc_managed, mc_malloc_async);
 * mc_host_register; mc_free of non-pool memory, whatever it waits for (libcuda refuses
 * cuMemFree there, even of a pointer allocated before the launch); mc_fini, and the primary
 * context's release or reset, of the function's own context; and any wait for a host
 * function the worker has not yet run, which would never end: a synchronize of the
 * function's own stream, and a synchronize of a stream or event that waits on a later
 * function's count.  Other calls, such as a query of another stream, run normally.  A pool
 * piece's mc_free is not refused.  A function may allocate on
 * another context.  Query and event calls on its own stream report it not ready until it
 * has returned.  Returns MC_EINVAL for a foreign stream.  A launch returns the fault status
 * of its stream's channel when that channel has faulted, and a function queued behind a
 * fault does not run.
 *
 * mc_stream_add_callback queues `callback(stream, status, user_data)` the same way.  `stream`
 * is the handle the caller gave (NULL, MC_STREAM_LEGACY, MC_STREAM_PER_THREAD or the
 * stream), not libmc's record for it.  Its status is MC_OK, or the fault of the work it
 * waited for.  `flags` must be 0, and a NULL callback is MC_EINVAL; both queue nothing.
 *
 * Threads, inside a function or callback.  The worker runs it on the same context as the
 * caller, so the rule above is not kept for free: the worker and the caller thread may be
 * in the context at once, and libmc takes no lock.  What holds: a call from the function
 * is safe only while the caller thread makes no call into that context (for example it is
 * blocked in mc_stream_synchronize or mc_event_synchronize on the stream the function
 * runs in, or on a stream whose work the function waits for).  Then the function may
 * query any stream, record or query events, and synchronize an idle stream, all of which
 * libcuda allows (libcuda-research stream/host_func_call).  It may not allocate, or wait
 * for a host function it would wait for itself (MC_ENOT_PERMITTED, see above).  Otherwise a call
 * from the function races with the caller on the streams, the channel pool and the mempool, so the
 * caller must not make a call into the context while such a call runs. */
typedef void (*mc_host_fn_t)(void *user_data);
typedef void (*mc_stream_callback_t)(mc_stream_t *stream, mc_status_t status, void *user_data);

/* Queue fn(user_data) in stream; see the block above. */
MC_API mc_status_t mc_launch_host_func(mc_ctx_t *ctx, mc_stream_t *stream, mc_host_fn_t fn,
                                       void *user_data);

/* Queue callback(stream, status, user_data) in stream; see the block above. */
MC_API mc_status_t mc_stream_add_callback(mc_ctx_t *ctx, mc_stream_t *stream,
                                          mc_stream_callback_t callback, void *user_data,
                                          unsigned int flags);

/* ── Stream memory operations ──────────────────────────────────────────────
 *
 * A write stores `value` at `addr` once the stream's earlier work has run; a wait
 * holds the stream until the 32- or 64-bit cell at `addr` satisfies its condition
 * against `value`.  The flags are libcuda's CU_STREAM_WRITE_VALUE_* and
 * CU_STREAM_WAIT_VALUE_* values, the same numbers.  A write takes no flag; a wait's
 * condition is GEQ (cyclic: (*addr - value) >= 0), EQ, AND, or NOR, and FLUSH is
 * MC_EUNSUPPORTED on a GPU that cannot flush remote writes.  Each call takes the
 * context first, as the rest of this header does. */
#define MC_STREAM_WRITE_VALUE_DEFAULT 0x0u
#define MC_STREAM_WRITE_VALUE_NO_MEMORY_BARRIER 0x1u
#define MC_STREAM_WAIT_VALUE_GEQ 0x0u
#define MC_STREAM_WAIT_VALUE_EQ 0x1u
#define MC_STREAM_WAIT_VALUE_AND 0x2u
#define MC_STREAM_WAIT_VALUE_NOR 0x3u
#define MC_STREAM_WAIT_VALUE_FLUSH (1u << 30)

/* A batch's op types: CUstreamBatchMemOpType's numbers.  libmc implements the four
 * value ops and BARRIER; FLUSH_REMOTE_WRITES is MC_EUNSUPPORTED, and ATOMIC_REDUCTION
 * and an unknown type are MC_EINVAL. */
#define MC_STREAM_MEM_OP_WAIT_VALUE_32 1u
#define MC_STREAM_MEM_OP_WRITE_VALUE_32 2u
#define MC_STREAM_MEM_OP_FLUSH_REMOTE_WRITES 3u
#define MC_STREAM_MEM_OP_WAIT_VALUE_64 4u
#define MC_STREAM_MEM_OP_WRITE_VALUE_64 5u
#define MC_STREAM_MEM_OP_BARRIER 6u
#define MC_STREAM_MEM_OP_ATOMIC_REDUCTION 8u

/* One op of a batch: `operation` as above, `addr` the cell, `value` (its low 32
 * bits for a 32-bit op), and `flags` as the single call's. */
typedef struct mc_stream_batch_mem_op {
    unsigned int operation;
    void *addr;
    uint64_t value;
    unsigned int flags;
} mc_stream_batch_mem_op_t;

/* Most ops a batch takes, as cuStreamBatchMemOp's (count must be below 256). */
#define MC_STREAM_BATCH_MEM_OP_MAX 255u

/* Store `value` at `addr` in `stream`, after the work before it.  MC_EINVAL for a
 * addr, a stream of another context, or a flag other than the default;
 * MC_EUNSUPPORTED for an op the context does not support. */
MC_API mc_status_t mc_stream_write_value32(mc_ctx_t *ctx, mc_stream_t *stream, void *addr,
                                           uint32_t value, unsigned int flags);
MC_API mc_status_t mc_stream_write_value64(mc_ctx_t *ctx, mc_stream_t *stream, void *addr,
                                           uint64_t value, unsigned int flags);

/* Hold `stream`, after the work before the call, until the cell at `addr`
 * satisfies the wait's condition against `value`.  The host does not block.
 * MC_EINVAL for a NULL addr, a stream of another context, or an undefined
 * flag; MC_EUNSUPPORTED for FLUSH on a GPU that lacks it. */
MC_API mc_status_t mc_stream_wait_value32(mc_ctx_t *ctx, mc_stream_t *stream, void *addr,
                                          uint32_t value, unsigned int flags);
MC_API mc_status_t mc_stream_wait_value64(mc_ctx_t *ctx, mc_stream_t *stream, void *addr,
                                          uint64_t value, unsigned int flags);

/* Queue `count` ops on `stream` in order, as one submission.  `flags` must be 0.
 * Every op is checked before the first is queued: MC_EINVAL for a count above
 * MC_STREAM_BATCH_MEM_OP_MAX, a null addr or array, or an op or flag refused as
 * above; MC_EUNSUPPORTED for FLUSH_REMOTE_WRITES; MC_EINVAL for ATOMIC_REDUCTION and an
 * unknown type. */
MC_API mc_status_t mc_stream_batch_mem_op(mc_ctx_t *ctx, mc_stream_t *stream, unsigned int count,
                                          mc_stream_batch_mem_op_t *ops, unsigned int flags);

/* The attach flags, as CUmemAttach_flags. */
#define MC_STREAM_ATTACH_GLOBAL 0x1u
#define MC_STREAM_ATTACH_HOST 0x2u
#define MC_STREAM_ATTACH_SINGLE 0x4u

/* Associate `length` bytes at `addr` with `stream`, as libcuda's cuStreamAttachMemAsync
 * answers it (stream/memops, stream/stream_claims): managed memory attaches, any length;
 * pageable host memory attaches where the device has pageable memory access; device,
 * pinned and registered memory and a NULL address are MC_EINVAL, as is a flag other than
 * the three attach flags and MC_STREAM_ATTACH_SINGLE on the NULL stream.  Nothing is
 * submitted. */
MC_API mc_status_t mc_stream_attach_mem_async(mc_ctx_t *ctx, mc_stream_t *stream, void *addr,
                                              size_t length, unsigned int flags);

/* The record flags, as CUevent_record_flags. */
#define MC_EVENT_RECORD_DEFAULT 0x0u
#define MC_EVENT_RECORD_EXTERNAL 0x1u

/* Record `event` in `stream` with `flags`, as mc_event_record.  EXTERNAL marks a
 * stream-capture node and is MC_EILLEGAL_STATE outside a capture, which libmc has
 * no way to start.  An event is timed unless made with MC_EVENT_DISABLE_TIMING; an
 * untimed event has no elapsed time (see mc_event_elapsed_time). */
MC_API mc_status_t mc_event_record_with_flags(mc_ctx_t *ctx, mc_event_t *event, mc_stream_t *stream,
                                              unsigned int flags);

/* The time from `start`'s record to `end`'s, in milliseconds, as cuEventElapsedTime:
 * MC_EHANDLE for a null event, one never recorded, or one made with DISABLE_TIMING,
 * MC_ENOTREADY while either record has not completed, MC_EINVAL for a null `out_ms`.
 * The value is the difference of the two GPU timer readings, in milliseconds: negative
 * when `end` was recorded before `start` (libcuda's value there is not measured). */
MC_API mc_status_t mc_event_elapsed_time(mc_ctx_t *ctx, float *out_ms, mc_event_t *start,
                                         mc_event_t *end);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_STREAM_H */
