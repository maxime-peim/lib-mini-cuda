/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/submit.h — submitting a pushbuffer segment to a channel, and reading
 * whether its submissions have retired.  Implemented by channel/submit.c.
 *
 * The submission order (pushbuffer, GPFIFO entry, USERD GPPut, then the
 * doorbell) and its fence discipline are properties of the implementation.
 * Waiting for the GPU is channel/sync.h's; the method-stream and GPFIFO-entry
 * builders are hal/methods.h's.
 */
#ifndef MC_CHANNEL_SUBMIT_H
#define MC_CHANNEL_SUBMIT_H

#include "channel/channel.h"
#include "context/context.h"

#include <mc/mc.h>

#include <stdint.h>

/* Channel submission.  Every submission reserves bytes of the channel's
 * pushbuffer ring and releases the next value of the channel's semaphore,
 * which only ever counts up, so up to MC_CHANNEL_MAX_INFLIGHT submissions can
 * be in flight and any of them can be waited on by its payload:
 *
 *     pb = mc__channel_begin(ch, &payload);   // waits for room
 *     end = <write methods at pb, releasing payload last>;
 *     mc__channel_publish(ch, end, ctx->vf_doorbell);
 *     mc__channel_wait(ch, payload);          // channel/sync.h
 *
 * A submission's last method must release its payload: retiring is what
 * frees its bytes and GPFIFO entries for reuse.  Pass a null doorbell to
 * publish arms the channel without ringing it, for a GPU-side agent to ring.
 * See channel/submit.c for the produce -> fence -> publish contract. */
#define MC_CHANNEL_MAX_INFLIGHT (MC_CHANNEL_SLOTS - 1)

/* The largest reservation leaves room for others behind it in the ring. */
static_assert(MC_PB_SUBMIT_MAX <= MC_PB_SIZE / 2, "a reservation fits the ring twice over");

/* A submission takes at most two GPFIFO entries (an extended-base entry and
 * the real one), and a full ring would read as empty. */
static_assert(2 * MC_CHANNEL_MAX_INFLIGHT < MC_GPFIFO_ENTRIES, "GPFIFO ring too shallow");

/* USERD GPPut bump, then the VF doorbell ring, in that order, fenced.  The
 * work-submit token is what the doorbell carries. */
void mc__ring_doorbell(const mc_arch_desc_t *arch, void *userd, uint32_t new_gp_put,
                       volatile uint32_t *vf_doorbell, uint32_t work_submit_token);

/* Reserve `bytes` (1 to MC_PB_SUBMIT_MAX) of the pushbuffer ring, contiguous,
 * and return where to write the methods, with `out_payload` set to the
 * semaphore value that retires them.  Blocks until earlier submissions have
 * retired enough of the ring, and returns nullptr once the channel has
 * faulted.  mc__channel_begin reserves MC_PB_SUBMIT_BYTES. */
uint32_t *mc__channel_begin_bytes(mc_channel_t *ch, uint32_t bytes, uint32_t *out_payload);
uint32_t *mc__channel_begin(mc_channel_t *ch, uint32_t *out_payload);

/* Hand the methods begun last, which end at `end`, to the GPU: write their
 * GPFIFO entry, advance GPPut and, unless `vf_doorbell` is null, ring the
 * doorbell.  Returns MC_EINTERNAL when they are empty or overrun the bytes
 * reserved. */
mc_status_t mc__channel_publish(mc_channel_t *ch, const uint32_t *end,
                                volatile uint32_t *vf_doorbell);

/* Whether the submission that releases `payload` has completed.  The compare
 * is circular, so the 32-bit counter may wrap. */
bool mc__channel_retired(const mc_channel_t *ch, uint32_t payload);

/* Whether RM has torn the channel down, which it reports through the channel's
 * error notifier.  A faulted channel's pending payloads never retire. */
bool mc__channel_faulted(const mc_channel_t *ch);

/* MC_OK while the channel can make progress.  Otherwise the status its
 * pending work gets, which never finishes:
 *   - its own fault, from RM's error code as libcuda maps it (libcuda-research
 *     module/fault): MC_EILLEGAL_ADDRESS for an MMU fault, MC_ELAUNCH_FAILED
 *     for anything else.  libcuda tells a trap from a misaligned access, both
 *     a graphics exception to RM; libmc cannot yet;
 *   - or, when its next submission waits on a channel that is broken, that
 *     channel's status: a fault passes along the waits (mc__channel_depend). */
mc_status_t mc__channel_fault_status(const mc_channel_t *ch);

/* Record that submission `payload` of `ch` waits for `on` to reach
 * `on_payload`: call it for every semaphore acquire written on another
 * channel, between mc__channel_begin and the publish. */
void mc__channel_depend(mc_channel_t *ch, uint32_t payload, const mc_channel_t *on,
                        uint32_t on_payload);

#endif /* MC_CHANNEL_SUBMIT_H */
