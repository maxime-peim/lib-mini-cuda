/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * hal/detect.h — GPU identification and backend selection.
 */
#ifndef MC_HAL_DETECT_H
#define MC_HAL_DETECT_H

#include "hal/arch.h"

#include <nvtypes.h>

/* Identify the GPU behind (h_client, h_device, h_subdevice) and select its
 * backend, verifying that the device exposes the classes that backend will
 * allocate.
 *
 * Returns 0 with *out_arch set, or -1 with a diagnostic already logged --
 * unknown architecture, missing class, or a failed query.  Callers map the
 * failure to MC_EARCH.
 *
 * Must run after the subdevice exists (the arch query is subdevice-scoped)
 * and before any architecture-specific object is allocated. */
int mc__detect_arch(int ctl_fd, NvHandle h_client, NvHandle h_device, NvHandle h_subdevice,
                    const mc_arch_desc_t **out_arch);

/* The backend for a chip, from NV2080_CTRL_CMD_MC_GET_ARCH_INFO's architecture
 * and implementation, or the one MC_ARCH_FORCE names; nullptr if none.  It
 * logs nothing and checks no class: mc__detect_arch does both. */
const mc_arch_desc_t *mc__arch_resolve(NvU32 architecture, NvU32 implementation);

#endif /* MC_HAL_DETECT_H */
