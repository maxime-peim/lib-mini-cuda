/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/process.h — where the process stands for libmc's entry points
 * (gpu/process.c): before mc_driver_init, between it and exit, or exiting.
 */
#ifndef MC_GPU_PROCESS_H
#define MC_GPU_PROCESS_H

#include <mc/mc.h>

/* Any thread, no lock.  What an entry point answers before its arguments:
 * MC_ENOT_INITIALIZED before mc_driver_init has succeeded, MC_EDEINITIALIZED
 * once the process has begun to exit, MC_OK between. */
mc_status_t mc__process_state(void);

/* mc_driver_init has succeeded: mark the process ready and register the
 * atexit handler that marks it exiting.  Once; a unit test that builds a
 * context by hand calls it too. */
void mc__process_ready(void);

#endif /* MC_GPU_PROCESS_H */
