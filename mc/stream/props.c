/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/props.c — the host-side rules of stream flags, priority, id and
 * attributes (stream/props.h).
 */
#include "stream/props.h"

bool mc__stream_flags_valid(unsigned int flags) {
    return (flags & ~MC_STREAM_NON_BLOCKING) == 0;
}

int mc__stream_clamp_priority(int priority) {
    if (priority < MC_STREAM_PRIORITY_GREATEST) {
        return MC_STREAM_PRIORITY_GREATEST;
    }

    return priority > MC_STREAM_PRIORITY_LEAST ? MC_STREAM_PRIORITY_LEAST : priority;
}

uint64_t mc__stream_next_id(void) {
    static uint64_t last;

    return __atomic_add_fetch(&last, 1, __ATOMIC_RELAXED);
}

int mc__stream_attr_slot(mc_stream_attr_t attr) {
    switch (attr) {
    case MC_STREAM_ATTR_ACCESS_POLICY_WINDOW:
        return 0;
    case MC_STREAM_ATTR_SYNC_POLICY:
        return 1;
    case MC_STREAM_ATTR_PRIORITY:
        return 2;
    case MC_STREAM_ATTR_MEM_SYNC_DOMAIN:
        return 3;
    default:
        return -1;
    }
}
