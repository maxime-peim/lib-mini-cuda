/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/carrier_channel.c — DMA and compute channels in a carrier VA
 * space (experimental/carrier_vas.h), for the research paths.  The pushbuffer,
 * GPFIFO+USERD and semaphore are RM allocations, each mapped into the carrier
 * through its own NV50_MEMORY_VIRTUAL; the FB carrier keeps them in vidmem,
 * reached through BAR1.  The RM handle ladder, the engine object, the
 * work-submit token and the error notifier are channel/channel.c's.
 */

#include "experimental/carrier_channel.h"

#include "base/log.h"
#include "channel/sync.h"
#include "context/context.h"
#include "driver/rm.h"
#include "experimental/carrier_vas.h"
#include "experimental/ext.h"
#include "gpu/vaspace.h"

#include <nvtypes.h>

#include <class/cl2080_notification.h> /* NV2080_ENGINE_TYPE_GR0 */
#include <class/cla06fsubch.h>         /* NVA06F_SUBCHANNEL_COPY_ENGINE / _COMPUTE */

#include <stdlib.h>
#include <string.h>

/* The size of a carrier-path buffer other than the GPFIFO+USERD block: the
 * pushbuffer, the semaphore, the compute QMD, CB0 and SASS images, and the
 * scratch page.  Each is mapped as one whole 2 MiB big page, which is the size the
 * carrier path has always used (MC_GPFIFO_USERD_SIZE).  Nothing measured says a
 * smaller carrier mapping is safe, so these keep it.  The UVM path sizes the same
 * buffers to its own measured MC_PB_SIZE and MC_SEMA_SIZE. */
#define CARRIER_BUF_SIZE MC_GPFIFO_USERD_SIZE

/* The token cell a DMA channel carries when asked (MC_DMA_TOKEN_CELL). */
#define TOKEN_CELL_BYTES 4

/* Free one RM handle under `parent`, if it was allocated. */
static void free_handle(mc_ctx_t *ctx, NvHandle parent, NvHandle h, const char *label) {
    if (h != 0) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, parent, h, label);
    }
}

/* Allocate one channel-resource buffer (PB / GPFIFO+USERD / sema) with a
 * host-visible CPU pointer.  The aperture is picked by the carrier kind:
 *
 *   MC_VAS_KIND_CARRIER     → sysmem allocation; the CPU pointer is the real
 *                             backing memory.
 *   MC_VAS_KIND_CARRIER_FB  → vidmem allocation; the CPU pointer is a
 *                             BAR1-aliased view of the FB pages (REFLECTED
 *                             mapping).  PBDMA and the SMs read FB directly
 *                             through the GPU MMU; the host alias is for the
 *                             one-time SET_OBJECT pushbuffer writes and for
 *                             diagnostics.
 *
 * `is_userd` marks the one buffer that carries USERD.  On an architecture whose
 * runlist entry cannot hold an arbitrary host physical address
 * (cap.userd_requires_vidmem, Ampere), that buffer is forced to vidmem even in a
 * sysmem carrier, because RM rejects the channel otherwise.  See the field comment
 * in hal/arch.h.  This is libcuda's recipe too: GPFIFO + USERD in FB, pushbuffer and
 * semaphore in sysmem.
 *
 * `*out_h_mem` and `*out_cpu_ptr` are populated on success.  Returns 0 on success,
 * -1 on failure. */
static int channel_alloc_resource(mc_ctx_t *ctx, mc_va_space_kind_t kind, NvU64 size, bool is_userd,
                                  NvHandle *out_h_mem, void **out_cpu_ptr) {
    bool want_vidmem =
        (kind == MC_VAS_KIND_CARRIER_FB) || (is_userd && ctx->arch->cap.userd_requires_vidmem);

    *out_cpu_ptr = nullptr;
    if (kind != MC_VAS_KIND_CARRIER && kind != MC_VAS_KIND_CARRIER_FB) {
        return -1;
    }

    if (!want_vidmem) {
        return mc__rm_alloc_sysmem_wc_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device,
                                         size, nullptr, out_h_mem, out_cpu_ptr) == NV_OK
                   ? 0
                   : -1;
    }

    /* No VA-pool placement: a BAR1 alias for a channel resource needs no GPU VA equal
     * to its CPU VA (the carrier gives the GPU its own VA).  The UVM channel takes the
     * same shape for its GPFIFO+USERD, which is the placement measured working on
     * GA100. */
    return mc__rm_alloc_vidmem_bar1_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device,
                                       size, ctx->arch->lay.vidmem_align_bytes, nullptr, out_h_mem,
                                       out_cpu_ptr) == NV_OK
               ? 0
               : -1;
}

/*
 * channel_alloc_via_carrier — allocate the GPFIFO+USERD, pushbuffer and semaphore,
 * map each into the carrier VAS, allocate TSG, channel and the engine object, fetch
 * the work-submit token, and schedule.  Each core buffer gets its own
 * NV50_MEMORY_VIRTUAL carrier via mc__va_space_dma_map_resource: one carrier per
 * source hMemory, with RM picking the GPU VA, as libcuda does (mc/README.md, "VA
 * spaces").
 *
 * The caller must have set ch->type, ch->carrier->vas_id, ch->subchannel and ch->engine_type.
 * Returns 0 on success, -1 on failure.  Partial state is freed by channel_free_core.
 */
static int channel_alloc_via_carrier(mc_ctx_t *ctx, mc_channel_t *ch) {
    mc_va_space_t *vas = &ctx->ext->vas[ch->carrier->vas_id];
    void *gpfifo_cpu_ptr = nullptr;
    void *pb_cpu_ptr = nullptr;
    void *sema_cpu_ptr = nullptr;

    if (!mc__va_space_kind_is_carrier(vas->kind)) {
        return -1;
    }

    /* The three core buffers, with the aperture the VAS kind picks.  The first one
     * carries USERD, so the architecture may force it to vidmem as well. */
    if (channel_alloc_resource(ctx, vas->kind, MC_GPFIFO_USERD_SIZE,
                               /*is_userd=*/true, &ch->h_gpfifo_mem, &gpfifo_cpu_ptr) != 0) {
        return -1;
    }

    ch->gpfifo_cpu = gpfifo_cpu_ptr;
    ch->gpfifo_ring = (volatile uint32_t *)gpfifo_cpu_ptr;
    ch->userd_cpu = (char *)gpfifo_cpu_ptr + MC_USERD_OFFSET;

    if (channel_alloc_resource(ctx, vas->kind, CARRIER_BUF_SIZE,
                               /*is_userd=*/false, &ch->h_pb_mem, &pb_cpu_ptr) != 0) {
        return -1;
    }

    ch->pb_cpu = (uint32_t *)pb_cpu_ptr;

    if (channel_alloc_resource(ctx, vas->kind, CARRIER_BUF_SIZE,
                               /*is_userd=*/false, &ch->h_sema_mem, &sema_cpu_ptr) != 0) {
        return -1;
    }

    ch->sema_ptr = (volatile uint32_t *)sema_cpu_ptr;
    *ch->sema_ptr = 0;

    ch->gpfifo_gpu_va =
        mc__va_space_dma_map_resource(ctx, vas, ch->h_gpfifo_mem, MC_GPFIFO_USERD_SIZE);
    if (!ch->gpfifo_gpu_va) {
        return -1;
    }

    ch->pb_gpu_va = mc__va_space_dma_map_resource(ctx, vas, ch->h_pb_mem, CARRIER_BUF_SIZE);
    if (!ch->pb_gpu_va) {
        return -1;
    }

    ch->sema_gpu_va = mc__va_space_dma_map_resource(ctx, vas, ch->h_sema_mem, CARRIER_BUF_SIZE);
    if (!ch->sema_gpu_va) {
        return -1;
    }

    /* MC_DMA_SYSMEM_SEMA: a sysmem release-sema cell besides the one above.  Posted
     * writes from one Requester ID into one address space (sysmem) stay ordered, so
     * the semaphore write cannot land in host DRAM ahead of an earlier data write from
     * the same channel, and the host can poll this cell as a valid completion.  The
     * research paths ask for it on the FB carrier's victim channel, whose own cell is
     * in FB (experimental/sm_owner.c, mc__sm_owner_submit). */
    if (ch->type == MC_CH_TYPE_DMA && (ch->carrier->flags & MC_DMA_SYSMEM_SEMA)) {
        void *sema_sys_cpu = nullptr;
        ch->carrier->sema_sysmem_gpu_va = mc__va_space_alloc_scratch_wc(
            ctx, vas, MC_SEMA_SIZE, &ch->carrier->h_sema_sysmem_mem, &sema_sys_cpu);
        if (!ch->carrier->sema_sysmem_gpu_va) {
            return -1;
        }

        ch->carrier->sema_sysmem_ptr = (volatile uint32_t *)sema_sys_cpu;
        *ch->carrier->sema_sysmem_ptr = 0;
    }

    /* TSG, channel and engine object on the carrier's VAS. */
    if (mc__rm_alloc_tsg(ctx->ctl_fd, ctx->arch->cls.channel_group, ctx->h_client, ctx->h_device,
                         ch->engine_type, vas->h_vaspace, &ch->h_tsg) != NV_OK) {
        return -1;
    }

    if (mc__channel_open_notifier(ctx, ch) != 0) {
        return -1;
    }

    ch->gpfifo_entries = MC_GPFIFO_ENTRIES;
    if (mc__rm_alloc_channel(ctx->ctl_fd, ctx->arch->cls.channel_gpfifo, ctx->h_client, ch->h_tsg,
                             &(mc_rm_channel_spec_t){
                                 .h_error = ch->h_error_mem,
                                 .gpfifo_offset = ch->gpfifo_gpu_va,
                                 .gpfifo_entries = ch->gpfifo_entries,
                                 .engine_type = ch->engine_type,
                                 .h_userd = ch->h_gpfifo_mem,
                                 .userd_offset = MC_USERD_OFFSET,
                             },
                             &ch->h_channel) != NV_OK) {
        return -1;
    }

    /* The channel's kind picks the engine class.  The engine type does not: a compute
     * channel may sit on any engine, so inferring the class from it would allocate the
     * wrong one. */
    if (mc__channel_alloc_engine(ctx, ch, ch->type == MC_CH_TYPE_COMPUTE) != NV_OK) {
        return -1;
    }

    if (mc__channel_fetch_token(ctx, ch) != NV_OK) {
        return -1;
    }

    if (mc__rm_gpfifo_schedule(ctx->ctl_fd, ctx->h_client, ch->h_channel) != NV_OK) {
        return -1;
    }

    ch->gp_put = 0;
    ch->sema_payload = 0;
    return 0;
}

/*
 * channel_free_core — drain and disable the channel, then unmap and free the core
 * GPFIFO+USERD, pushbuffer and semaphore.  Best-effort: every step checks its own
 * precondition, so partial-init states are safe.
 *
 * Each kind's *_channel_fini calls this first, then unmaps and frees its own extras.
 * The order matters: the channel may have outstanding GPU work that references
 * those PTEs, and drain plus disable ensures no SM, CE or PBDMA touches them after
 * this returns.
 */
static void channel_free_core(mc_ctx_t *ctx, mc_channel_t *ch) {
    /* Drain (best-effort). */
    if (ch->userd_cpu != nullptr) {
        mc__drain_channel(ch, MC_TIMEOUT_MS);
    }

    /* Disable the channel before unmapping anything it might still dereference. */
    if (ch->h_channel && ctx->ctl_fd >= 0) {
        mc__rm_channel_disable(ctx->ctl_fd, ctx->h_client, ch->h_channel);
    }

    /* Release each per-resource carrier, which takes ownership of its entry in
     * vas->carriers[], so the h_mem can be freed below.  Allocation order: gpfifo,
     * pb, sema, then the sysmem sema when present (a no-op for other channels). */
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[ch->carrier->vas_id], ch->h_gpfifo_mem);
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[ch->carrier->vas_id], ch->h_pb_mem);
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[ch->carrier->vas_id], ch->h_sema_mem);
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[ch->carrier->vas_id],
                                 ch->carrier->h_sema_sysmem_mem);

    /* CPU-side mappings. */
    if (ch->gpfifo_cpu) {
        mc__va_pool_unmap(ch->gpfifo_cpu, MC_GPFIFO_USERD_SIZE);
    }

    if (ch->pb_cpu) {
        mc__va_pool_unmap(ch->pb_cpu, CARRIER_BUF_SIZE);
    }

    if (ch->sema_ptr) {
        mc__va_pool_unmap((void *)ch->sema_ptr, CARRIER_BUF_SIZE);
    }

    if (ch->carrier->sema_sysmem_ptr) {
        mc__va_pool_unmap((void *)ch->carrier->sema_sysmem_ptr, MC_SEMA_SIZE);
    }

    if (ch->error_notifier) {
        mc__va_pool_unmap((void *)ch->error_notifier, MC_ERROR_NOTIFIER_SIZE);
    }

    /* RM handles, in reverse alloc order. */
    if (ctx->ctl_fd >= 0 && ctx->h_client) {
        mc__channel_free_handles(ctx, ch);
        free_handle(ctx, ctx->h_device, ch->carrier->h_sema_sysmem_mem, "h_sema_sysmem_mem");
        free_handle(ctx, ctx->h_device, ch->h_sema_mem, "h_sema_mem");
        free_handle(ctx, ctx->h_device, ch->h_pb_mem, "h_pb_mem");
        free_handle(ctx, ctx->h_device, ch->h_gpfifo_mem, "h_gpfifo_mem");
    }
}

/* ── DMA channels ─────────────────────────────────────────────────────────────
 *
 * A copy-engine channel in a carrier VAS (sysmem or FB carrier).  The core buffers
 * follow the VAS's aperture rule, as channel_alloc_resource describes.  The caller
 * asks for the optional resources (MC_DMA_*, channel/channel.h) it needs.
 *
 * `slot` selects which mc_ext.vas[] entry to attach to; the caller owns `ch`,
 * zeroed, and decides what it is used for (a host-authored channel, or the SM
 * author's victim).  Every carrier CE channel shares the one non-GRCE LCE
 * copy-engine selection picked: an engine takes many channels, and they run
 * one at a time, so spreading them would buy nothing.
 */
int mc__dma_channel_init(mc_ctx_t *ctx, mc_channel_t *ch, mc_vas_t slot, NvU32 lce_engine_type,
                         unsigned flags) {
    mc_va_space_t *vas = &ctx->ext->vas[slot];
    struct mc_carrier_extras *ex = calloc(1, sizeof(*ex));
    void *cpu = nullptr;

    /* Before the type, which tells fini there is something to free. */
    if (ex == nullptr) {
        return -1;
    }

    ch->arch = ctx->arch;
    ch->carrier = ex;
    ex->flags = flags;
    ex->vas_id = slot;
    ch->type = MC_CH_TYPE_DMA;
    ch->subchannel = NVA06F_SUBCHANNEL_COPY_ENGINE;
    ch->engine_type = lce_engine_type;

    if (channel_alloc_via_carrier(ctx, ch) != 0) {
        return -1;
    }

    /* The token cell is always sysmem, whatever the carrier kind, so the host can read
     * and write it through a normal CPU pointer. */
    if (flags & MC_DMA_TOKEN_CELL) {
        ex->token_cell_gpu_va =
            mc__va_space_alloc_scratch_wc(ctx, vas, TOKEN_CELL_BYTES, &ex->h_token_mem, &cpu);
        if (!ex->token_cell_gpu_va) {
            return -1;
        }

        ex->token_cell = (volatile uint32_t *)cpu;
        *ex->token_cell = 0;
    }

    MC_DEBUG_LOG("mc_dma_channel ok: vas=%d ch=0x%x token_gpu_va=0x%llx work_token=0x%x", (int)slot,
                 ch->h_channel, (unsigned long long)ex->token_cell_gpu_va, ch->work_submit_token);
    return 0;
}

void mc__dma_channel_fini(mc_ctx_t *ctx, mc_channel_t *ch) {
    struct mc_carrier_extras *ex;
    mc_vas_t slot;

    /* Never brought up: mc__dma_channel_init sets the type first. */
    if (ch->type != MC_CH_TYPE_DMA) {
        return;
    }

    ex = ch->carrier;
    slot = (mc_vas_t)ex->vas_id;

    /* Core first: drain and disable, so no copy can still read the token cell we are
     * about to unmap. */
    channel_free_core(ctx, ch);

    /* Token cell: release its carrier, then unmap and free it.  The carrier VAS and
     * the BAR1 doorbell PTE belong to the context, not to this channel. */
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[slot], ex->h_token_mem);
    if (ex->token_cell) {
        mc__va_pool_unmap((void *)ex->token_cell, TOKEN_CELL_BYTES);
    }

    if (ctx->ctl_fd >= 0 && ctx->h_client) {
        free_handle(ctx, ctx->h_device, ex->h_token_mem, "dma_ch.token_cell");
    }

    free(ex);
    memset(ch, 0, sizeof(*ch));
}

/* ── Compute channels ─────────────────────────────────────────────────────────
 *
 * A compute channel in the same carrier VAS as the DMA channel, so the SMs walk the
 * same page directory and reach the BAR1 doorbell PTE that experimental/ext.c maps there.
 * It runs on the architecture's compute engine (GR0) and allocates the
 * architecture's compute class (cls.compute).  The kernels it runs are staged by
 * its user, the research paths (experimental/ext.c).
 */

int mc__compute_channel_init(mc_ctx_t *ctx, mc_channel_t *ch, mc_vas_t slot) {
    /* Before the type, which tells fini there is something to free. */
    ch->carrier = calloc(1, sizeof(*ch->carrier));
    if (ch->carrier == nullptr) {
        return -1;
    }

    ch->carrier->vas_id = slot;
    ch->arch = ctx->arch;
    ch->type = MC_CH_TYPE_COMPUTE;
    ch->subchannel = NVA06F_SUBCHANNEL_COMPUTE;
    ch->engine_type = NV2080_ENGINE_TYPE_GR0;

    if (channel_alloc_via_carrier(ctx, ch) != 0) {
        return -1;
    }

    MC_DEBUG_LOG("mc_compute_channel ok: vas=%d tsg=0x%x ch=0x%x compute=0x%x "
                 "gpfifo_gpu_va=0x%llx token=0x%x",
                 (int)slot, ch->h_tsg, ch->h_channel, ch->h_engine,
                 (unsigned long long)ch->gpfifo_gpu_va, ch->work_submit_token);
    return 0;
}

/* Teardown for the compute channel.  Best-effort.  Does NOT free the carrier VAS,
 * which belongs to the context. */
void mc__compute_channel_fini(mc_ctx_t *ctx, mc_channel_t *ch) {
    /* Never brought up: mc__compute_channel_init sets the type first. */
    if (ch->type != MC_CH_TYPE_COMPUTE) {
        return;
    }

    /* Drain and disable, so no kernel can still be running when the caller
     * frees what it staged for one. */
    channel_free_core(ctx, ch);
    free(ch->carrier);
    memset(ch, 0, sizeof(*ch));
}
