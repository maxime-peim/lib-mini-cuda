/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/engine.h — copy-engine selection, implemented by
 * channel/engine.c on top of the driver/rm.c controls.
 */
#ifndef MC_CHANNEL_ENGINE_H
#define MC_CHANNEL_ENGINE_H

#include <nvtypes.h>

/* Write the NV2080_ENGINE_TYPE_COPY* of every present, sysmem-capable LCE
 * that is not a GRCE to `out`, in LCE order, at most `max` of them.  Returns
 * the count; 0 if there is none or the query failed. */
int mc__list_copy_engines(int ctl_fd, NvHandle h_client, NvHandle h_subdevice, NvU32 *out, int max);

#endif /* MC_CHANNEL_ENGINE_H */
