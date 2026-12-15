/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/rm_channel.h — the channel-stack wrappers implemented by driver/rm_channel.c:
 * the TSG, the channel, the copy-engine and compute objects on it, GPFIFO scheduling
 * and the disable before a teardown.  Library-internal.
 */
#ifndef MC_DRIVER_RM_CHANNEL_H
#define MC_DRIVER_RM_CHANNEL_H

#include <nvtypes.h>

#include <nvstatus.h>

/* KEPLER_CHANNEL_GROUP_A (TSG) under `root` and `device`.  engine_type must match
 * the CE object's engineType, which is the value channel/engine.c picked. */
NV_STATUS mc__rm_alloc_tsg(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle device,
                           NvU32 engine_type, NvHandle vaspace, NvHandle *out_tsg);

/* What a GPFIFO channel is made of.  The ring is at `gpfifo_offset` (a GPU VA)
 * with `gpfifo_entries` entries, USERD at `userd_offset` in `h_userd`'s memory,
 * and RM writes robust-channel errors to `h_error`.  `h_share` is the
 * FERMI_CONTEXT_SHARE_A the channel runs in, or 0 for the TSG's own VA space;
 * `flags` are NVOS04_FLAGS_*. */
typedef struct mc_rm_channel_spec {
    NvHandle h_error;
    NvU64 gpfifo_offset;
    NvU32 gpfifo_entries;
    NvU32 engine_type;
    NvHandle h_userd;
    NvU64 userd_offset;
    NvHandle h_share;
    NvU32 flags;
} mc_rm_channel_spec_t;

/* A GPFIFO channel of class `hclass` in the TSG `tsg`, as `spec` describes. */
NV_STATUS mc__rm_alloc_channel(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle tsg,
                               const mc_rm_channel_spec_t *spec, NvHandle *out_channel);

/* A copy-engine object of class `hclass` on `channel`.  `version` is an
 * NVB0B5_ALLOCATION_PARAMETERS_VERSION_*: with VERSION_1 `engine` is an
 * NV2080_ENGINE_TYPE, with VERSION_0 a copy-engine instance. */
NV_STATUS mc__rm_alloc_ce(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle channel, NvU32 version,
                          NvU32 engine, NvHandle *out_ce);

/* FERMI_CONTEXT_SHARE_A under the TSG `tsg`, in `vaspace`, with
 * NV_CTXSHARE_ALLOCATION_FLAGS `flags`. */
NV_STATUS mc__rm_alloc_share(int ctl_fd, NvHandle root, NvHandle tsg, NvHandle vaspace, NvU32 flags,
                             NvHandle *out_share);

/* A compute object of class `hclass` on `channel`. */
NV_STATUS mc__rm_alloc_compute(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle channel,
                               NvHandle *out_compute);

/* NVA06F_CTRL_CMD_GPFIFO_SCHEDULE: put the channel's TSG on the runlist. */
NV_STATUS mc__rm_gpfifo_schedule(int ctl_fd, NvHandle h_client, NvHandle h_channel);

/* The same control with bEnable=FALSE, logged and not retried, for teardown. */
NV_STATUS mc__rm_channel_disable(int ctl_fd, NvHandle h_client, NvHandle h_channel);

/* NVA06C_CTRL_CMD_GPFIFO_SCHEDULE on a TSG: put every channel in it on the
 * runlist (`enable`), or take them off, logged and not retried. */
NV_STATUS mc__rm_tsg_schedule(int ctl_fd, NvHandle h_client, NvHandle h_tsg, bool enable);

/* NV2080_CTRL_CMD_GR_GET_CTX_BUFFER_SIZE: the size of `h_channel`'s GR context
 * buffers, in *out_bytes. */
NV_STATUS mc__rm_gr_ctx_buffer_size(int ctl_fd, NvHandle h_client, NvHandle h_subdevice,
                                    NvHandle h_channel, NvU64 *out_bytes);

#endif /* MC_DRIVER_RM_CHANNEL_H */
