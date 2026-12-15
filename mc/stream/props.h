/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/props.h — the host-side rules of a stream's flags, priority, id and
 * attributes, apart from the stream record (stream/stream.c) so they can be
 * tested without a GPU.
 */
#ifndef MC_STREAM_PROPS_H
#define MC_STREAM_PROPS_H

#include <mc/mc_stream.h>

#include <stdint.h>

/* The flags a stream accepts: MC_STREAM_NON_BLOCKING and 0. */
bool mc__stream_flags_valid(unsigned int flags);

/* `priority` clamped to [MC_STREAM_PRIORITY_GREATEST, MC_STREAM_PRIORITY_LEAST],
 * as libcuda clamps a creation priority or an attribute (libcuda-research
 * cards/stream/cuStreamCreate.md). */
int mc__stream_clamp_priority(int priority);

/* A fresh stream id, unique within the process.  Starts at 1. */
uint64_t mc__stream_next_id(void);

/* The slot of attribute `attr` in a stream's attribute table, or -1 for an
 * attribute libmc does not hold (the launch-only ones, unknown IDs). */
int mc__stream_attr_slot(mc_stream_attr_t attr);

#define MC_STREAM_ATTR_SLOTS 4

#endif /* MC_STREAM_PROPS_H */
