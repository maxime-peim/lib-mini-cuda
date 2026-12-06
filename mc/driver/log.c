/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/log.c — the verbose-logging gate behind the log macros of
 * internal/log.h.  In the driver layer because every part of libmc logs.
 */

#include "internal/log.h"

#include <stdlib.h>

/* ── Logging gate ─────────────────────────────────────────────────────────
 * Library logging is stderr-only, uncoloured, and prefixed "[mc]".
 * Set MC_VERBOSE=1 in the environment to enable DEBUG output.
 */
static int debug_enabled = -1;

int mc__debug(void) {
    if (debug_enabled == -1) {
        const char *v = getenv("MC_VERBOSE");
        debug_enabled = (v != nullptr && v[0] != '\0' && v[0] != '0');
    }

    return debug_enabled;
}
