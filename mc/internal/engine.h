/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * internal/engine.h — engine selection and clock policy, implemented by
 * core/engine.c on top of the driver/rm.c controls.
 */
#ifndef MC_INTERNAL_ENGINE_H
#define MC_INTERNAL_ENGINE_H

#include <nvtypes.h>

/* The NV2080_ENGINE_TYPE_COPY* of the first present, sysmem-capable LCE that
 * is not a GRCE, or (NvU32)-1 if there is none. */
NvU32 mc__pick_non_grce_lce(int ctl_fd, NvHandle h_client, NvHandle h_subdevice);

/* Ask RM to hold the GPU at boost clocks for the client's lifetime. */
void mc__perf_boost(int ctl_fd, NvHandle client, NvHandle subdevice);

#endif /* MC_INTERNAL_ENGINE_H */
