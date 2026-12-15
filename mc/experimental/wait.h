/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/wait.h — the research paths' synchronous run, which gives up
 * with MC_ETIMEOUT (mc_experimental.h) after MC_TIMEOUT_MS without progress:
 * a kernel that never exits is the failure it reports.  Implemented by
 * experimental/wait.c, on channel/sync.h's waits.
 */
#ifndef MC_EXPERIMENTAL_WAIT_H
#define MC_EXPERIMENTAL_WAIT_H

#include "channel/channel.h"

#include <mc/mc.h>

#include <stdint.h>

/* Publish the segment whose methods end at `end`, then wait for it to retire,
 * giving up after MC_TIMEOUT_MS without progress. */
mc_status_t mc__channel_run(mc_channel_t *ch, const uint32_t *end, volatile uint32_t *vf_doorbell);

#endif /* MC_EXPERIMENTAL_WAIT_H */
