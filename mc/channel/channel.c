/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/channel.c — channel bring-up and teardown in the UVM VA space.  Each
 * channel is owned by whoever brought it up: the pool (channel/pool.c), a
 * stream, or the research paths, whose carrier channels are
 * experimental/carrier_channel.c's.
 *
 * GPFIFO+USERD is vidmem, the pushbuffer and semaphore are sysmem, all mapped
 * at GPU VA == CPU VA and registered with UVM.  The RM handle ladder, the
 * engine-class choice, the work-submit token and the error notifier are shared
 * with the carrier shape.  The copy engine that mc__pick_non_grce_lce selects
 * flows unchanged through the TSG, the channel and the CE object: RM
 * cross-checks it at each allocation.
 *
 * Declared in channel/channel.h; driven by context/context.c.
 */

#define _GNU_SOURCE
#include "channel/channel.h"

#include "base/log.h"
#include "channel/submit.h"
#include "channel/sync.h"
#include "context/context.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/vaspace.h"

#include <nvtypes.h>

#include <class/cl2080_notification.h> /* NV2080_ENGINE_TYPE_GR0 */
#include <class/cla06fsubch.h>         /* NVA06F_SUBCHANNEL_COPY_ENGINE / _COMPUTE */
#include <class/clb0b5sw.h>            /* NVB0B5_ALLOCATION_PARAMETERS_VERSION_1 */
#include <ctrl/ctrlc36f.h>             /* NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN */
#include <nvos.h>                      /* NV_CHANNELGPFIFO_NOTIFICATION_TYPE__SIZE_1 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* ── Shared with the carrier shape ───────────────────────────────────────── */

/* Free one RM handle under `parent`, if it was allocated (a zero handle was never
 * allocated).  Teardown calls this with the ioctl fd and client already checked. */
static void free_handle(mc_ctx_t *ctx, NvHandle parent, NvHandle h, const char *label) {
    if (h != 0) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, parent, h, label);
    }
}

void mc__channel_free_handles(mc_ctx_t *ctx, mc_channel_t *ch) {
    free_handle(ctx, ch->h_channel, ch->h_engine, "h_engine");
    free_handle(ctx, ch->h_tsg, ch->h_channel, "h_channel");
    free_handle(ctx, ctx->h_device, ch->h_tsg, "h_tsg");
    free_handle(ctx, ctx->h_device, ch->h_error_mem, "h_error_mem");
}

/* The channel's error notifier: sysmem RM writes and the host reads, so it needs
 * no GPU mapping.  Sized for every NV_CHANNELGPFIFO_NOTIFICATION type, as UVM's own
 * channels are (nvGpuOpsChannelAllocate). */
static_assert(NV_CHANNELGPFIFO_NOTIFICATION_TYPE__SIZE_1 * sizeof(NvNotification) <=
                  MC_ERROR_NOTIFIER_SIZE,
              "error notifier page too small");

int mc__channel_open_notifier(mc_ctx_t *ctx, mc_channel_t *ch) {
    void *cpu = nullptr;

    if (mc__rm_alloc_sysmem_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device,
                               MC_ERROR_NOTIFIER_SIZE, nullptr, &ch->h_error_mem, &cpu) != NV_OK) {
        return -1;
    }

    ch->error_notifier = cpu;
    memset(cpu, 0, MC_ERROR_NOTIFIER_SIZE);
    return 0;
}

NV_STATUS mc__channel_alloc_engine(mc_ctx_t *ctx, mc_channel_t *ch, bool compute) {
    if (compute) {
        return mc__rm_alloc_compute(ctx->ctl_fd, ctx->arch->cls.compute, ctx->h_client,
                                    ch->h_channel, &ch->h_engine);
    }

    return mc__rm_alloc_ce(ctx->ctl_fd, ctx->arch->cls.dma_copy, ctx->h_client, ch->h_channel,
                           NVB0B5_ALLOCATION_PARAMETERS_VERSION_1, ch->engine_type, &ch->h_engine);
}

/* The work-submit token, which the doorbell carries to wake this channel. */
NV_STATUS mc__channel_fetch_token(mc_ctx_t *ctx, mc_channel_t *ch) {
    NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS token_params = {};
    NV_STATUS st;

    st = mc__rm_control(ctx->ctl_fd, ctx->h_client, ch->h_channel,
                        NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN, &token_params,
                        sizeof(token_params));
    if (st == NV_OK) {
        ch->work_submit_token = token_params.workSubmitToken;
    }

    return st;
}

/* ── UVM channels ─────────────────────────────────────────────────────────────
 *
 * The context's default channel, and every stream's channels, share one shape: a CE or
 * compute channel in the UVM-managed VAS.  These do NOT use channel_alloc_via_carrier.
 * GPFIFO+USERD lives in vidmem, BAR1-mapped through mc__rm_map_memory_at.  The pushbuffer
 * and semaphore live in sysmem.  Each is UVM-mapped at GPU VA == CPU VA, and the channel
 * is registered with UVM through UVM_REGISTER_CHANNEL.  The GPFIFO+USERD region must be
 * UVM-mapped before the channel is constructed, because RM reads gpFifoOffset at that
 * time; the pushbuffer and semaphore are UVM-mapped afterwards.
 *
 * Every channel registers the same reserved window: UVM places each channel's RM-owned
 * resources in a hole inside it (find_va_in_range in uvm_user_channel.c), so the window
 * is shared rather than carved up.  A CE channel has no such resources.  A compute
 * channel's TSG has its GR context buffers, whose size libcuda's 3.6 MiB window on an A2
 * shows.
 *
 * A compute channel also gets its launch arena (MC_ARENA_*).
 */

/* The launch arena: sysmem holding a compute channel's QMDs and CB0s, UVM-mapped at its
 * CPU VA. */
int mc__channel_open_arena(mc_ctx_t *ctx, mc_channel_t *ch) {
    struct mc_uvm_extras *ex = &ch->x.uvm;
    void *arena = mc__va_pool_reserve(MC_ARENA_SIZE, "launch arena");

    if (arena == nullptr) {
        return -1;
    }

    if (mc__rm_alloc_sysmem_wc_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device,
                                  MC_ARENA_SIZE, arena, &ex->h_arena_mem, &arena) != NV_OK) {
        mc__va_pool_unmap(arena, MC_ARENA_SIZE);
        return -1;
    }

    ex->arena_cpu = arena;
    if (mc__uvm_map_buffer_range_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                    ex->h_arena_mem, (NvU64)(uintptr_t)arena, MC_ARENA_SIZE, 0,
                                    "launch arena") != NV_OK) {
        return -1;
    }

    ex->arena_mapped = true;
    return 0;
}

/* Reverse of mc__channel_open_arena, for a drained channel. */
void mc__channel_close_arena(mc_ctx_t *ctx, mc_channel_t *ch) {
    struct mc_uvm_extras *ex = &ch->x.uvm;

    if (ex->arena_mapped && ctx->uvm_fd >= 0) {
        mc__uvm_unmap_buffer(ctx->uvm_fd, ctx->gpu_inst_uuid, (NvU64)(uintptr_t)ex->arena_cpu,
                             MC_ARENA_SIZE, "launch arena");
        mc__uvm_free_range(ctx->uvm_fd, (NvU64)(uintptr_t)ex->arena_cpu, "launch arena");
    }

    if (ex->arena_cpu) {
        mc__va_pool_unmap(ex->arena_cpu, MC_ARENA_SIZE);
    }

    if (ctx->ctl_fd >= 0 && ctx->h_client) {
        free_handle(ctx, ctx->h_device, ex->h_arena_mem, "h_arena_mem");
    }

    ex->arena_mapped = false;
    ex->arena_cpu = nullptr;
    ex->h_arena_mem = 0;
    ex->setup_done = false;
}

static_assert((NvU64)MC_CHANNEL_SLOTS * (MC_ARENA_QMD_SLOT + MC_ARENA_CB0_SLOT) <= MC_ARENA_SIZE,
              "launch arena too small for one QMD and CB0 per segment");
