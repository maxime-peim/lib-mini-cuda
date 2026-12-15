/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * hal/launch.h — launch arithmetic shared by every QMD version, implemented
 * by hal/launch.c.  Pure: no fds, no channels.
 */
#ifndef MC_HAL_LAUNCH_H
#define MC_HAL_LAUNCH_H

#include "hal/arch.h"

#include <stdint.h>

/* Choose the SM shared-memory carve-outs for a launch and write the QMD's
 * MIN/TARGET/MAX_SM_CONFIG_SHARED_MEM_SIZE encodings into `launch`, from
 * its shared_bytes and block.  False when the block needs more shared
 * memory than the largest carve-out, or more warps than an SM holds. */
bool mc__smem_config(const struct mc_arch_sm *sm, struct mc_launch_desc *launch);

#endif /* MC_HAL_LAUNCH_H */
