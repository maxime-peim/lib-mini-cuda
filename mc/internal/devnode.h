/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * internal/devnode.h — the NVIDIA device node paths.  Separate from
 * internal/types.h so driver/ can name them without the architecture layer.
 */
#ifndef MC_INTERNAL_DEVNODE_H
#define MC_INTERNAL_DEVNODE_H

#define MC_CONTROL_DEV_PATH "/dev/nvidiactl"
/* The per-GPU device node is "/dev/nvidia<index>".  The control node above is
 * shared across GPUs; only the device node selects which card RM binds the
 * client to.  mc_init_ex builds ctx->dev_path from the requested index with
 * MC_DEVICE_DEV_PATH_FMT, and every open of the device node routes through
 * that string rather than a fixed "/dev/nvidia0". */
#define MC_DEVICE_DEV_PATH_FMT "/dev/nvidia%d"
/* Enough for "/dev/nvidia" + a 32-bit index + NUL. */
#define MC_DEV_PATH_MAX 32

#endif /* MC_INTERNAL_DEVNODE_H */
