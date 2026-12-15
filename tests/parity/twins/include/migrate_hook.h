/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * migrate_hook.h — the UVM_MIGRATE calls the twin has made, recorded by the
 * tracer (tracer.c): the semaphore cell each names, the payload, UVM's status
 * and the thread.  The twin can then read the cell its stream waits on.  The
 * same calls as libcuda-research's include/migrate_hook.h, whose probes
 * define their own ioctl; a twin's ioctl is the tracer's.
 */
#ifndef MC_MIGRATE_HOOK_H
#define MC_MIGRATE_HOOK_H

#include <nvtypes.h>

#include <nvstatus.h>

#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <unistd.h>

typedef struct {
    NvU64 cell;
    NvU32 payload;
    NV_STATUS status;
    pid_t tid;
} migrate_call_t;

/* How many UVM_MIGRATE calls so far, and the i-th. */
int migrate_count(void);
migrate_call_t migrate_call(int i);

/* The cell a call names against its payload, read now: "payload",
 * "payload-1", "payload+2"... */
static inline const char *migrate_cell_vs_payload(migrate_call_t c, char *buf, size_t len) {
    int32_t d = (int32_t)(*(volatile const NvU32 *)(uintptr_t)c.cell - c.payload);

    if (d == 0) {
        snprintf(buf, len, "payload");
    } else {
        snprintf(buf, len, "payload%+d", d);
    }

    return buf;
}

/* Who made the call, asked from the twin's main thread: it, or another
 * (libmc's worker). */
static inline const char *migrate_by(migrate_call_t c) {
    return c.tid == gettid() ? "caller" : "thread";
}

#endif
