/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/init.h — mc_driver_init's process state (gpu/init.c, libmc's cuInit) as
 * the device queries and the contexts read it: the lock and the accessors.
 * Taking a GPU is gpu/acquire.h's, sharing host memory gpu/host_share.h's.
 */
#ifndef MC_GPU_INIT_H
#define MC_GPU_INIT_H

#include "gpu/gpu.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <nvstatus.h>

/* The lock over the process state above: the GPU table, the RM client and the
 * fds.  The device queries hold it across their RM calls, so a call never reads
 * the state while mc_driver_init changes it. */
void mc__state_lock(void);
void mc__state_unlock(void);

/* Call with the state lock held.  The number of GPUs in CUDA ordinal order,
 * or MC_ENOTREADY before mc_driver_init has succeeded. */
mc_status_t mc__gpu_count(int *count);

/* Call with the state lock held.  Copies the read-only record of CUDA ordinal
 * `ordinal` to *out.  MC_ENOTREADY before mc_driver_init has succeeded,
 * MC_EINVAL for a bad ordinal. */
mc_status_t mc__gpu_lookup(int ordinal, mc_gpu_t *out);

/* Call with the state lock held.  The mc_status_t for an RM status. */
mc_status_t mc__gpu_status(NV_STATUS st);

/* Call with the state lock held.  GPU name string of subdevice `sub`, one RM
 * control, as libcuda's cuDeviceGetName reads it. */
NV_STATUS mc__gpu_name(NvHandle sub, char name[64]);

#endif /* MC_GPU_INIT_H */
