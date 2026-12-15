/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/sync.h — how the host waits for the GPU on a channel: until a
 * submission retires, until a semaphore cell reaches a value, and until a
 * channel drains at teardown.  Implemented by channel/sync.c.
 *
 * The GPU retires submissions and writes the semaphore; these functions decide
 * how long the host is willing to wait and what it does when the channel
 * faults.  The submission itself is channel/submit.h's job.
 */
#ifndef MC_CHANNEL_SYNC_H
#define MC_CHANNEL_SYNC_H

#include "channel/channel.h"

#include <mc/mc.h>

#include <stdint.h>
#include <time.h> /* struct timespec */

/* Block until `payload` retires, however long the work runs, as libcuda's
 * synchronize does.  Returns the fault's status (mc__channel_fault_status) once the channel has
 * faulted. */
mc_status_t mc__channel_wait(const mc_channel_t *ch, uint32_t payload);

/* mc_experimental.h's MC_ETIMEOUT, which a stable header cannot name: only a
 * wait with a limit returns it, which outside teardown only the research
 * paths set. */
#define MC__ETIMEOUT ((mc_status_t)1000)

/* Like mc__channel_wait, but gives up with MC__ETIMEOUT after `timeout_ms`
 * without the semaphore moving: for a channel the GPU itself rings, which
 * never faults when the GPU simply never rings it.  0 means no limit. */
mc_status_t mc__channel_wait_for(const mc_channel_t *ch, uint32_t payload, uint32_t timeout_ms);

/* Poll a semaphore cell outside a channel's own timeline, such as the SM-authored
 * path's sysmem cell, until it equals `expected`.  Gives up with MC__ETIMEOUT
 * after MC_TIMEOUT_MS, counted from `t0`. */
mc_status_t mc__channel_poll_sema(volatile uint32_t *cell, uint32_t expected, struct timespec t0);

/* Wait until the channel has consumed everything submitted, or `timeout_ms`
 * elapses.  Called from teardown so the channel is idle before its resources
 * are freed.  Teardown-tolerant: it warns and returns on timeout, and the
 * channel disable that follows preempts whatever is still in flight. */
void mc__drain_channel(mc_channel_t *ch, long timeout_ms);

#endif /* MC_CHANNEL_SYNC_H */
