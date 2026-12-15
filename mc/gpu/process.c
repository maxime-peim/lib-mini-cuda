/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/process.c — where the process stands for libmc's entry points: before
 * mc_driver_init, between it and exit, or exiting (gpu/init.h).
 *
 * mc_driver_init registers an atexit handler when it first succeeds.  A
 * handler registered before mc_driver_init runs after it, and finds every
 * entry point answering MC_EDEINITIALIZED with no driver call, as libcuda's
 * own handler, registered in cuInit, leaves its callers (libcuda-research
 * memory/mem_states).  It is only a mark: the kernel reclaims everything at
 * exit, and a thread still running finds its objects intact.
 */
#include "gpu/process.h"

#include "base/log.h"

#include <stdlib.h>

static bool g_ready;
static bool g_exiting;

static void mark_exiting(void) {
    __atomic_store_n(&g_exiting, true, __ATOMIC_RELEASE);
}

void mc__process_ready(void) {
    if (__atomic_exchange_n(&g_ready, true, __ATOMIC_ACQ_REL)) {
        return;
    }

    if (atexit(mark_exiting) != 0) {
        MC_ERROR_LOG("mc_driver_init: atexit: no handler, so calls at exit will not return "
                     "MC_EDEINITIALIZED");
    }
}

mc_status_t mc__process_state(void) {
    if (__atomic_load_n(&g_exiting, __ATOMIC_ACQUIRE)) {
        return MC_EDEINITIALIZED;
    }

    return __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) ? MC_OK : MC_ENOT_INITIALIZED;
}
