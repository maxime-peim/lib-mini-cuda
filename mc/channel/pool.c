/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/pool.c — the context's channel pool (channel/pool.h), built in the
 * order libcuda's context creation builds it (libcuda-research
 * cards/init/cuCtxCreate.md):
 *
 *   1. the graphics TSG and its context share;
 *   2. the GPFIFO+USERD block, BAR1- and UVM-mapped, and the pushbuffer block;
 *   3. per graphics channel: its error notifier, the channel (alternate
 *      channels on the TSG's second runqueue), its compute and copy objects,
 *      its work-submit token and its GR context-buffer size; the semaphore
 *      block after the first channel;
 *   4. each graphics channel registered with UVM over the context-buffer
 *      window, then the TSG scheduled;
 *   5. per copy engine, a TSG of copy channels, each registered with UVM over
 *      nothing, then the TSG scheduled.
 *
 * The pool owns the TSGs, the share and the three blocks; a channel owns its
 * notifier, its RM objects and, for a graphics channel that has launched, its
 * launch arena (channel/channel.c).
 */

#include "channel/pool.h"

#include "base/log.h"
#include "channel/sync.h"
#include "context/context.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/vaspace.h"

#include <nvtypes.h>

#include <alloc/alloc_channel.h>       /* NVOS04_FLAGS_GROUP_CHANNEL_RUNQUEUE */
#include <class/cl2080_notification.h> /* NV2080_ENGINE_TYPE_* */
#include <class/cla06fsubch.h>         /* NVA06F_SUBCHANNEL_* */
#include <class/clb0b5sw.h>            /* NVB0B5_ALLOCATION_PARAMETERS_VERSION_0 */
#include <nvmisc.h>                    /* DRF_NUM */
#include <nvos.h>                      /* NV_CTXSHARE_ALLOCATION_FLAGS_SUBCONTEXT_ASYNC */

#include <stdlib.h>
#include <string.h>

/* measured: A2 615.71.09; varies with the libcuda release.  H100 PCIe 615.71.09 agrees.
 * The pushbuffer block is 48 MiB with 8 copy channels (A2) and 56 MiB with 12
 * (H100): 32 MiB, and 2 MiB per copy channel.  Each channel uses MC_PB_SIZE of
 * it, at MC_PB_SIZE * its slot. */
#define POOL_PB_BASE_BYTES (32ULL << 20)
#define POOL_PB_PER_COPY_CHANNEL (2ULL << 20)

/* measured: A2 615.71.09; varies with the libcuda release.  H100 PCIe 615.71.09 agrees.
 * The semaphore block: 2 MiB of cached sysmem, MC_SEMA_SIZE per channel. */
#define POOL_SEMA_BYTES (2ULL << 20)

/* measured: A2 615.71.09; varies with the libcuda release.  H100 PCIe 615.71.09 agrees.
 * The copy-engine instance of libcuda's copy objects (VERSION_0): 1 on every
 * graphics channel, whose runqueue RM resolves to a GRCE, and the engine's own
 * index on a copy TSG's channels.  Graphics channels 2, 4, 6 and 8 (odd `k`)
 * run on the TSG's second runqueue (open_channel). */
#define POOL_GR_COPY_INSTANCE 1u

static int pool_channels(const mc_pool_t *pool) {
    return MC_POOL_GR_CHANNELS + pool->copy_tsgs * MC_POOL_COPY_CHANNELS;
}

static NvU64 round_up(NvU64 v, NvU64 to) {
    return (v + to - 1) / to * to;
}

/* A block of `bytes` at CPU VA == GPU VA, UVM-mapped: vidmem behind a BAR1
 * mapping, or sysmem, write-combined or cached. */
typedef enum {
    BLOCK_VIDMEM,
    BLOCK_SYS_WC,
    BLOCK_SYS_CACHED
} block_kind_t;

static int open_block(mc_ctx_t *ctx, block_kind_t kind, NvU64 bytes, const char *label,
                      NvHandle *out_h, uint8_t **out_cpu, bool *out_mapped) {
    void *at = mc__va_pool_reserve(bytes, label);
    void *cpu = nullptr;
    NV_STATUS st;

    if (at == nullptr) {
        return -1;
    }

    switch (kind) {
    case BLOCK_VIDMEM:
        st = mc__rm_alloc_vidmem(ctx->ctl_fd, ctx->h_client, ctx->h_device, bytes,
                                 ctx->arch->lay.vidmem_align_bytes, out_h, nullptr);
        if (st == NV_OK) {
            st = mc__rm_map_memory_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device,
                                      *out_h, 0, bytes, 0, at, &cpu);
        }

        break;
    case BLOCK_SYS_WC:
        st = mc__rm_alloc_sysmem_wc_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device,
                                       bytes, at, out_h, &cpu);
        break;
    default:
        st = mc__rm_alloc_sysmem_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device, bytes,
                                    at, out_h, &cpu);
        break;
    }

    if (st != NV_OK) {
        mc__va_pool_unmap(at, bytes);
        return -1;
    }

    *out_cpu = cpu;
    if (mc__uvm_map_buffer_range_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                    *out_h, (NvU64)(uintptr_t)cpu, bytes, 0, label) != NV_OK) {
        return -1;
    }

    *out_mapped = true;
    return 0;
}

static void close_block(mc_ctx_t *ctx, NvU64 bytes, const char *label, NvHandle *h, uint8_t **cpu,
                        bool *mapped) {
    if (*mapped && ctx->uvm_fd >= 0) {
        mc__uvm_unmap_buffer(ctx->uvm_fd, ctx->gpu_inst_uuid, (NvU64)(uintptr_t)*cpu, bytes, label);
        mc__uvm_free_range(ctx->uvm_fd, (NvU64)(uintptr_t)*cpu, label);
    }

    if (*cpu != nullptr) {
        mc__va_pool_unmap(*cpu, bytes);
    }

    if (*h != 0 && ctx->ctl_fd >= 0) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, *h, label);
    }

    *mapped = false;
    *cpu = nullptr;
    *h = 0;
}

/* Channel `k` of the pool, in TSG `h_tsg`: its slot of each block, its error
 * notifier and the GPFIFO channel.  A graphics channel runs in the share, on
 * the TSG's second runqueue when `k` is odd. */
static int open_channel(mc_ctx_t *ctx, mc_pool_t *pool, int k, NvHandle h_tsg, bool graphics,
                        NvU32 engine_type) {
    mc_channel_t *ch = &pool->ch[k];
    uint8_t *slot = pool->slots + (NvU64)k * MC_POOL_SLOT_BYTES;
    NvU32 runqueue = (graphics && (k & 1)) ? NVOS04_FLAGS_GROUP_CHANNEL_RUNQUEUE_ONE
                                           : NVOS04_FLAGS_GROUP_CHANNEL_RUNQUEUE_DEFAULT;

    ch->arch = ctx->arch;
    ch->type = MC_CH_TYPE_UVM;
    ch->subchannel = graphics ? NVA06F_SUBCHANNEL_COMPUTE : NVA06F_SUBCHANNEL_COPY_ENGINE;
    ch->engine_type = engine_type;
    ch->h_tsg = h_tsg;
    ch->gpfifo_cpu = slot;
    ch->gpfifo_ring = (volatile uint32_t *)slot;
    ch->userd_cpu = slot + MC_POOL_USERD_OFFSET;
    ch->gpfifo_gpu_va = (NvU64)(uintptr_t)slot;
    ch->gpfifo_entries = MC_POOL_GPFIFO_ENTRIES;
    ch->pb_cpu = (uint32_t *)(pool->pb + (NvU64)k * MC_PB_SIZE);
    ch->pb_gpu_va = (NvU64)(uintptr_t)ch->pb_cpu;
    pool->count = k + 1;

    if (mc__channel_open_notifier(ctx, ch) != 0) {
        return -1;
    }

    return mc__rm_alloc_channel(
               ctx->ctl_fd, ctx->arch->cls.channel_gpfifo, ctx->h_client, h_tsg,
               &(mc_rm_channel_spec_t){
                   .h_error = ch->h_error_mem,
                   .gpfifo_offset = ch->gpfifo_gpu_va,
                   .gpfifo_entries = ch->gpfifo_entries,
                   .h_userd = pool->h_slots_mem,
                   .userd_offset = (NvU64)k * MC_POOL_SLOT_BYTES + MC_POOL_USERD_OFFSET,
                   .h_share = graphics ? pool->h_share : 0,
                   .flags = DRF_NUM(OS04, _FLAGS, _GROUP_CHANNEL_RUNQUEUE, runqueue),
               },
               &ch->h_channel) == NV_OK
               ? 0
               : -1;
}

/* A channel's semaphore: its MC_SEMA_SIZE of the semaphore block. */
static void attach_sema(mc_pool_t *pool, int k) {
    mc_channel_t *ch = &pool->ch[k];

    ch->sema_ptr = (volatile uint32_t *)(pool->sema + (NvU64)k * MC_SEMA_SIZE);
    ch->sema_gpu_va = (NvU64)(uintptr_t)ch->sema_ptr;
    *ch->sema_ptr = 0;
}

/* Graphics channel `i`: the channel, its compute and copy objects, its token
 * and its context-buffer size. */
static int open_gr_channel(mc_ctx_t *ctx, mc_pool_t *pool, int i) {
    mc_channel_t *ch = mc__pool_gr(pool, i);
    NvU64 bytes = 0;

    if (open_channel(ctx, pool, i, pool->h_gr_tsg, true, NV2080_ENGINE_TYPE_GR0) != 0 ||
        mc__rm_alloc_compute(ctx->ctl_fd, ctx->arch->cls.compute, ctx->h_client, ch->h_channel,
                             &ch->h_engine) != NV_OK ||
        mc__rm_alloc_ce(ctx->ctl_fd, ctx->arch->cls.dma_copy, ctx->h_client, ch->h_channel,
                        NVB0B5_ALLOCATION_PARAMETERS_VERSION_0, POOL_GR_COPY_INSTANCE,
                        &pool->h_gr_copy[i]) != NV_OK ||
        mc__channel_fetch_token(ctx, ch) != NV_OK ||
        mc__rm_gr_ctx_buffer_size(ctx->ctl_fd, ctx->h_client, ctx->h_subdevice, ch->h_channel,
                                  &bytes) != NV_OK) {
        return -1;
    }

    if (bytes > pool->ctx_buffer_bytes) {
        pool->ctx_buffer_bytes = bytes;
    }

    return 0;
}

/* The graphics TSG: its share, the blocks, its channels, their UVM
 * registration over the context-buffer window, and its schedule. */
static int open_graphics(mc_ctx_t *ctx, mc_pool_t *pool) {
    NvHandle vaspace = ctx->gpu->h_vaspace;

    if (mc__rm_alloc_tsg(ctx->ctl_fd, ctx->arch->cls.channel_group, ctx->h_client, ctx->h_device,
                         NV2080_ENGINE_TYPE_GRAPHICS, 0, &pool->h_gr_tsg) != NV_OK ||
        mc__rm_alloc_share(ctx->ctl_fd, ctx->h_client, pool->h_gr_tsg, vaspace,
                           NV_CTXSHARE_ALLOCATION_FLAGS_SUBCONTEXT_ASYNC,
                           &pool->h_share) != NV_OK) {
        return -1;
    }

    if (open_block(ctx, BLOCK_VIDMEM, MC_GPFIFO_USERD_SIZE, "pool gpfifo+userd", &pool->h_slots_mem,
                   &pool->slots, &pool->slots_mapped) != 0 ||
        open_block(ctx, BLOCK_SYS_WC, pool->pb_bytes, "pool pushbuffer", &pool->h_pb_mem, &pool->pb,
                   &pool->pb_mapped) != 0) {
        return -1;
    }

    for (int i = 0; i < MC_POOL_GR_CHANNELS; i++) {
        if (open_gr_channel(ctx, pool, i) != 0) {
            return -1;
        }

        /* libcuda makes the semaphore block once the first channel is up. */
        if (i == 0 && open_block(ctx, BLOCK_SYS_CACHED, POOL_SEMA_BYTES, "pool semaphores",
                                 &pool->h_sema_mem, &pool->sema, &pool->sema_mapped) != 0) {
            return -1;
        }
    }

    pool->ctx_window_bytes = round_up(pool->ctx_buffer_bytes, MC_GPFIFO_USERD_SIZE);
    pool->ctx_window = mc__va_pool_reserve(pool->ctx_window_bytes, "pool context buffers");
    if (pool->ctx_window == nullptr) {
        return -1;
    }

    for (int i = 0; i < MC_POOL_GR_CHANNELS; i++) {
        mc_channel_t *ch = mc__pool_gr(pool, i);

        attach_sema(pool, i);
        if (mc__uvm_register_channel(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                     ch->h_channel, (NvU64)(uintptr_t)pool->ctx_window,
                                     pool->ctx_buffer_bytes) != NV_OK) {
            return -1;
        }

        ch->x.uvm.registered = true;
    }

    return mc__rm_tsg_schedule(ctx->ctl_fd, ctx->h_client, pool->h_gr_tsg, true) == NV_OK ? 0 : -1;
}

/* Copy TSG `t`, on copy engine `lce`: its channels, each with a copy object,
 * registered with UVM over nothing, then its schedule. */
static int open_copy_tsg(mc_ctx_t *ctx, mc_pool_t *pool, int t, NvU32 lce) {
    NvHandle *h_tsg = &pool->h_copy_tsg[t];

    if (mc__rm_alloc_tsg(ctx->ctl_fd, ctx->arch->cls.channel_group, ctx->h_client, ctx->h_device,
                         lce, ctx->gpu->h_vaspace, h_tsg) != NV_OK) {
        return -1;
    }

    for (int i = 0; i < MC_POOL_COPY_CHANNELS; i++) {
        int k = MC_POOL_GR_CHANNELS + t * MC_POOL_COPY_CHANNELS + i;
        mc_channel_t *ch = &pool->ch[k];

        if (open_channel(ctx, pool, k, *h_tsg, false, lce) != 0 ||
            mc__rm_alloc_ce(ctx->ctl_fd, ctx->arch->cls.dma_copy, ctx->h_client, ch->h_channel,
                            NVB0B5_ALLOCATION_PARAMETERS_VERSION_0,
                            NV2080_ENGINE_TYPE_COPY_IDX(lce), &ch->h_engine) != NV_OK ||
            mc__channel_fetch_token(ctx, ch) != NV_OK) {
            return -1;
        }

        attach_sema(pool, k);
    }

    for (int i = 0; i < MC_POOL_COPY_CHANNELS; i++) {
        mc_channel_t *ch = mc__pool_copy(pool, t, i);

        if (mc__uvm_register_channel(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                     ch->h_channel, 0, 0) != NV_OK) {
            return -1;
        }

        ch->x.uvm.registered = true;
    }

    return mc__rm_tsg_schedule(ctx->ctl_fd, ctx->h_client, *h_tsg, true) == NV_OK ? 0 : -1;
}

/* The least recently used of `n` channels from `first`, every `step`th, the
 * lowest index first among equals. */
static mc_channel_t *least_used(mc_pool_t *pool, int first, int n, int step) {
    int best = first;

    for (int i = 1; i < n; i++) {
        int k = first + i * step;

        if (pool->used[k] < pool->used[best]) {
            best = k;
        }
    }

    return &pool->ch[best];
}

int mc__pool_pick_init(mc_pool_t *pool, int copy_tsgs) {
    pool->copy_tsgs = copy_tsgs;
    pool->used = calloc((size_t)(MC_POOL_GR_CHANNELS + copy_tsgs * MC_POOL_COPY_CHANNELS),
                        sizeof(*pool->used));
    if (pool->used == nullptr) {
        return -1;
    }

    /* Channel 0 of each TSG counts as used by the context's creation, as
     * libcuda's does (stream/pool_pick), and the graphics one last. */
    pool->tick = 1;
    pool->used[0] = 1;
    for (int t = 0; t < copy_tsgs; t++) {
        pool->used[MC_POOL_GR_CHANNELS + t * MC_POOL_COPY_CHANNELS] = 1;
    }

    return 0;
}

mc_channel_t *mc__pool_pick_gr(mc_pool_t *pool) {
    return least_used(pool, 1 - pool->gr_runqueue, MC_POOL_GR_CHANNELS / 2, 2);
}

mc_channel_t *mc__pool_pick_copy(mc_pool_t *pool, int tsg) {
    return least_used(pool, MC_POOL_GR_CHANNELS + tsg * MC_POOL_COPY_CHANNELS,
                      MC_POOL_COPY_CHANNELS, 1);
}

void mc__pool_used(mc_pool_t *pool, const mc_channel_t *ch) {
    ptrdiff_t k;

    if (pool == nullptr || ch < pool->ch || ch >= pool->ch + pool->count) {
        return;
    }

    k = ch - pool->ch;

    pool->used[k] = ++pool->tick;
    if (k < MC_POOL_GR_CHANNELS) {
        pool->gr_runqueue = (int)(k & 1);
    }
}

int mc__pool_copy_tsg(const mc_pool_t *pool, bool to_device) {
    return to_device ? 0 : pool->copy_tsgs - 1;
}

int mc__pool_init(mc_ctx_t *ctx) {
    mc_pool_t *pool = calloc(1, sizeof(*pool));

    if (pool == nullptr) {
        return -1;
    }

    ctx->pool = pool;
    pool->h_copy_tsg = calloc((size_t)ctx->lce_count, sizeof(*pool->h_copy_tsg));
    pool->ch = calloc((size_t)(MC_POOL_GR_CHANNELS + ctx->lce_count * MC_POOL_COPY_CHANNELS),
                      sizeof(*pool->ch));
    if (pool->h_copy_tsg == nullptr || pool->ch == nullptr) {
        return -1;
    }

    if (mc__pool_pick_init(pool, ctx->lce_count) != 0) {
        return -1;
    }

    pool->pb_bytes = POOL_PB_BASE_BYTES +
                     (NvU64)pool->copy_tsgs * MC_POOL_COPY_CHANNELS * POOL_PB_PER_COPY_CHANNEL;
    MC_CHECK((NvU64)pool_channels(pool) * MC_POOL_SLOT_BYTES <= MC_GPFIFO_USERD_SIZE &&
                 (NvU64)pool_channels(pool) * MC_PB_SIZE <= pool->pb_bytes &&
                 (NvU64)pool_channels(pool) * MC_SEMA_SIZE <= POOL_SEMA_BYTES,
             "channel pool: %d channels overflow its blocks", pool_channels(pool));

    if (open_graphics(ctx, pool) != 0) {
        return -1;
    }

    for (int t = 0; t < pool->copy_tsgs; t++) {
        if (open_copy_tsg(ctx, pool, t, ctx->lce[t]) != 0) {
            return -1;
        }
    }

    /* Every graphics channel's launch arena now, so that no launch makes a
     * driver call, as none of libcuda's does (the user's choice).  Where
     * libcuda keeps its own QMDs and constant buffers is not measured. */
    for (int i = 0; mc_feature_supported(ctx, MC_FEAT_KERNEL_LAUNCH) && i < MC_POOL_GR_CHANNELS;
         i++) {
        if (mc__channel_open_arena(ctx, mc__pool_gr(pool, i)) != 0) {
            return -1;
        }
    }

    MC_DEBUG_LOG("channel pool: %d channels, graphics TSG 0x%x, %d copy TSGs, "
                 "context buffers 0x%" NvU64_fmtx,
                 pool->count, pool->h_gr_tsg, pool->copy_tsgs, pool->ctx_buffer_bytes);
    return 0;
}

/* Free one channel's own objects: its UVM registration, the copy object of a
 * graphics channel, the engine object, the channel, its notifier, and its
 * launch arena. */
static void close_channel(mc_ctx_t *ctx, mc_pool_t *pool, int k) {
    mc_channel_t *ch = &pool->ch[k];

    if (ch->x.uvm.registered && ctx->uvm_fd >= 0) {
        mc__uvm_unregister_channel(ctx->uvm_fd, ctx->h_client, ch->h_channel);
    }

    if (ch->error_notifier != nullptr) {
        mc__va_pool_unmap((void *)ch->error_notifier, MC_ERROR_NOTIFIER_SIZE);
    }

    mc__channel_close_arena(ctx, ch);
    if (ctx->ctl_fd >= 0 && ctx->h_client) {
        if (k < MC_POOL_GR_CHANNELS && pool->h_gr_copy[k] != 0) {
            mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ch->h_channel, pool->h_gr_copy[k],
                               "pool copy object");
        }

        if (ch->h_engine != 0) {
            mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ch->h_channel, ch->h_engine,
                               "pool engine object");
        }

        if (ch->h_channel != 0) {
            mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ch->h_tsg, ch->h_channel,
                               "pool channel");
        }

        if (ch->h_error_mem != 0) {
            mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, ch->h_error_mem,
                               "pool error notifier");
        }
    }

    memset(ch, 0, sizeof(*ch));
}

/* Drain every channel, take each TSG off the runlist, then free the channels,
 * the TSGs and share, and the blocks: nothing is unmapped while a channel
 * could still read it. */
void mc__pool_fini(mc_ctx_t *ctx) {
    mc_pool_t *pool = ctx->pool;

    if (pool == nullptr) {
        return;
    }

    for (int k = 0; k < pool->count; k++) {
        if (pool->ch[k].h_channel != 0 && pool->ch[k].sema_ptr != nullptr) {
            mc__drain_channel(&pool->ch[k], MC_TIMEOUT_MS);
        }
    }

    if (ctx->ctl_fd >= 0) {
        for (int t = 0; t < pool->copy_tsgs; t++) {
            if (pool->h_copy_tsg[t] != 0) {
                mc__rm_tsg_schedule(ctx->ctl_fd, ctx->h_client, pool->h_copy_tsg[t], false);
            }
        }

        if (pool->h_gr_tsg != 0) {
            mc__rm_tsg_schedule(ctx->ctl_fd, ctx->h_client, pool->h_gr_tsg, false);
        }
    }

    for (int k = pool->count - 1; k >= 0; k--) {
        close_channel(ctx, pool, k);
    }

    if (ctx->ctl_fd >= 0 && ctx->h_client) {
        for (int t = pool->copy_tsgs - 1; t >= 0; t--) {
            if (pool->h_copy_tsg[t] != 0) {
                mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, pool->h_copy_tsg[t],
                                   "pool copy TSG");
            }
        }

        if (pool->h_share != 0) {
            mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, pool->h_gr_tsg, pool->h_share,
                               "pool context share");
        }

        if (pool->h_gr_tsg != 0) {
            mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, pool->h_gr_tsg,
                               "pool graphics TSG");
        }
    }

    if (pool->ctx_window != nullptr) {
        mc__va_pool_unmap(pool->ctx_window, pool->ctx_window_bytes);
    }

    close_block(ctx, POOL_SEMA_BYTES, "pool semaphores", &pool->h_sema_mem, &pool->sema,
                &pool->sema_mapped);
    close_block(ctx, pool->pb_bytes, "pool pushbuffer", &pool->h_pb_mem, &pool->pb,
                &pool->pb_mapped);
    close_block(ctx, MC_GPFIFO_USERD_SIZE, "pool gpfifo+userd", &pool->h_slots_mem, &pool->slots,
                &pool->slots_mapped);
    free(pool->used);
    free(pool->ch);
    free(pool->h_copy_tsg);
    free(pool);
    ctx->pool = nullptr;
}
