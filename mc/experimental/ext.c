/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/ext.c — the research paths' hooks into a context
 * (mc_ctx_ext_t, context/context.h) and their state (experimental/ext.h).
 */

#include "experimental/ext.h"

#include "base/log.h"
#include "channel/channel.h"
#include "channel/submit.h"
#include "channel/sync.h"
#include "context/context.h"
#include "driver/rm.h"
#include "driver/rm_memory.h"
#include "experimental/carrier.h"
#include "experimental/carrier_channel.h"
#include "experimental/carrier_vas.h"
#include "experimental/kernels.h"
#include "gpu/vaspace.h"

#include <emmintrin.h>
#include <stdlib.h>
#include <string.h>

/* Each staged region is a whole 2 MiB allocation, the size the carrier path
 * has always used for its buffers (channel/channel.c, CARRIER_BUF_SIZE). */
#define CARRIER_BUF_SIZE MC_GPFIFO_USERD_SIZE

/* The compute scratch page: one dword the SM writes and the host reads.  It is a
 * BAR1-aliased vidmem allocation of CARRIER_BUF_SIZE, kept whole for the same
 * reason as the other carrier buffers.  The dword sits SCRATCH_DWORD_OFFSET bytes
 * into it.  The tree records no reason for that offset: the kernel stores to the
 * address it is passed, so the offset is only placement, and it is kept as is. */
#define SCRATCH_SIZE CARRIER_BUF_SIZE
#define SCRATCH_DWORD_OFFSET 32

static void free_handle(mc_ctx_t *ctx, NvHandle h, const char *label) {
    if (h != 0) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, h, label);
    }
}

/* Install the BAR1 USERMODE doorbell page as a PTE inside a carrier VAS, and
 * record its GPU VA for the VAS, so every channel bound to the VAS sees the same
 * doorbell address.  The page gets its own per-resource carrier like any other
 * resource. */
static int install_doorbell_pte(mc_ctx_t *ctx, mc_vas_t slot) {
    mc_va_space_t *vas = &ctx->ext->vas[slot];
    NvU64 gpu_va;

    if (!mc__va_space_kind_is_carrier(vas->kind)) {
        return -1;
    }

    if (ctx->ext->dbell_gpu_va[slot]) {
        return 0;
    }

    gpu_va = mc__va_space_dma_map_resource(ctx, vas, ctx->h_usermode_bar1, MC_USERMODE_SIZE);
    if (!gpu_va) {
        return -1;
    }

    ctx->ext->dbell_gpu_va[slot] = gpu_va;
    MC_DEBUG_LOG("BAR1 doorbell PTE installed in carrier VAS at gpu_va=0x%llx",
                 (unsigned long long)gpu_va);
    return 0;
}

/* The sysmem carrier VA space, for its copy channel and a compute channel.  The
 * doorbell PTE maps the BAR1 usermode aperture into the sysmem carrier, so
 * it only exists where that aperture does.  The FB carrier VAS holds channel
 * resources in FB with BAR1-aliased CPU mappings, so an SM-authored submission
 * never crosses PCIe except for the doorbell ring; it too needs the BAR1
 * aperture.  The carriers' mappings go with their VA spaces in mc_fini. */
static int ext_vaspaces_up(mc_ctx_t *ctx) {
    ctx->ext = calloc(1, sizeof(*ctx->ext));
    if (ctx->ext == nullptr) {
        MC_ERROR_LOG("calloc ext");
        return -1;
    }

    if (mc_feature_supported(ctx, MC_FEAT_CARRIER_SYSMEM) && mc__va_space_init_carrier(ctx) != 0) {
        return -1;
    }

    if (mc_feature_supported(ctx, MC_FEAT_CARRIER_SYSMEM) &&
        mc_feature_supported(ctx, MC_FEAT_CE_DOORBELL_RING) &&
        install_doorbell_pte(ctx, MC_VAS_SYSMEM_CARRIER) != 0) {
        return -1;
    }

    if (mc_feature_supported(ctx, MC_FEAT_CARRIER_FB)) {
        if (mc__va_space_init_carrier_fb(ctx) != 0) {
            return -1;
        }

        if (install_doorbell_pte(ctx, MC_VAS_FB_CARRIER) != 0) {
            return -1;
        }
    }

    return 0;
}

/* Allocate the QMD, CB0 and SASS regions for one compute kernel and stage its SASS
 * bytes.  Each region is a write-combined sysmem allocation in the carrier VAS with its
 * own GPU MMU PTE: a sysmem allocation is functionally identical to libcuda's vidmem
 * code pool for one launch, and far simpler to bring up. */
static int compute_module_init(mc_ctx_t *ctx, mc_vas_t slot, struct mc_compute_module *mod,
                               const uint8_t *sass_bytes, size_t sass_len) {
    mc_va_space_t *vas = &ctx->ext->vas[slot];
    void *qmd_cpu_ptr = nullptr;
    void *cb0_cpu_ptr = nullptr;
    void *sass_cpu_ptr = nullptr;
    void *scratch_cpu_ptr = nullptr;
    NvU64 scratch_base_gpu_va;

    mod->qmd_gpu_va =
        mc__va_space_alloc_scratch_wc(ctx, vas, CARRIER_BUF_SIZE, &mod->h_qmd_mem, &qmd_cpu_ptr);
    if (!mod->qmd_gpu_va) {
        return -1;
    }

    mod->qmd_cpu = (uint8_t *)qmd_cpu_ptr;

    mod->cb0_gpu_va =
        mc__va_space_alloc_scratch_wc(ctx, vas, CARRIER_BUF_SIZE, &mod->h_cb0_mem, &cb0_cpu_ptr);
    if (!mod->cb0_gpu_va) {
        return -1;
    }

    mod->cb0_cpu = (uint8_t *)cb0_cpu_ptr;

    mod->sass_gpu_va =
        mc__va_space_alloc_scratch_wc(ctx, vas, CARRIER_BUF_SIZE, &mod->h_sass_mem, &sass_cpu_ptr);
    if (!mod->sass_gpu_va) {
        return -1;
    }

    mod->sass_cpu = (uint8_t *)sass_cpu_ptr;

    /* The dword the kernel's store lands in, read back by mc_compute_get_scratch.  It
     * is BAR1-aliased vidmem, not sysmem: on H200 under driver 610, a sysmem scratch
     * store was not visible to the host although the completion semaphore fired, while
     * the same kernel's BAR1 doorbell store did arrive.  (That measurement is in
     * libcuda-research; no card and driver are cited here beyond these.) */
    if (mc__rm_alloc_vidmem_bar1_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device,
                                    SCRATCH_SIZE, ctx->arch->lay.vidmem_align_bytes, nullptr,
                                    &mod->h_scratch_mem, &scratch_cpu_ptr) != NV_OK) {
        return -1;
    }

    scratch_base_gpu_va = mc__va_space_dma_map_resource(ctx, vas, mod->h_scratch_mem, SCRATCH_SIZE);
    if (!scratch_base_gpu_va) {
        mc__va_pool_unmap(scratch_cpu_ptr, SCRATCH_SIZE);
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, mod->h_scratch_mem,
                           "compute_module.h_scratch_mem_rollback");
        mod->h_scratch_mem = 0;
        return -1;
    }

    mod->scratch_cpu = (volatile uint32_t *)((uint8_t *)scratch_cpu_ptr + SCRATCH_DWORD_OFFSET);
    mod->scratch_gpu_va = scratch_base_gpu_va + SCRATCH_DWORD_OFFSET;

    /* Stage the SASS once.  Each launch then patches only the QMD and CB0. */
    memcpy(mod->sass_cpu, sass_bytes, sass_len);
    _mm_sfence();
    return 0;
}

/* Release each region's carrier in reverse allocation order, unmap its CPU mapping,
 * then free its handle.  A partly built module is safe: release and free ignore the
 * handles that were never set. */
static void compute_module_fini(mc_ctx_t *ctx, mc_vas_t slot, struct mc_compute_module *mod) {
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[slot], mod->h_scratch_mem);
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[slot], mod->h_sass_mem);
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[slot], mod->h_cb0_mem);
    mc__va_space_release_carrier(ctx, &ctx->ext->vas[slot], mod->h_qmd_mem);

    /* Every CPU mapping compute_module_init made must go back, or the context leaks it.
     * The sizes mirror the allocation sites above. */
    if (mod->scratch_cpu) {
        mc__va_pool_unmap((uint8_t *)mod->scratch_cpu - SCRATCH_DWORD_OFFSET, SCRATCH_SIZE);
    }

    if (mod->sass_cpu) {
        mc__va_pool_unmap(mod->sass_cpu, CARRIER_BUF_SIZE);
    }

    if (mod->cb0_cpu) {
        mc__va_pool_unmap(mod->cb0_cpu, CARRIER_BUF_SIZE);
    }

    if (mod->qmd_cpu) {
        mc__va_pool_unmap(mod->qmd_cpu, CARRIER_BUF_SIZE);
    }

    if (ctx->ctl_fd >= 0 && ctx->h_client) {
        free_handle(ctx, mod->h_scratch_mem, "compute_module.h_scratch_mem");
        free_handle(ctx, mod->h_sass_mem, "compute_module.h_sass_mem");
        free_handle(ctx, mod->h_cb0_mem, "compute_module.h_cb0_mem");
        free_handle(ctx, mod->h_qmd_mem, "compute_module.h_qmd_mem");
    }
}

/* A carrier compute channel and the kernels it runs, one module each:
 *   - the store-dword kernel: one system-scope store, used by the doorbell demos;
 *   - the sm_owner kernel: the SM-authors-channel kernel, which builds a
 *     submission (pushbuffer, GPFIFO, USERD and doorbell) from one SM thread.
 * Each module has its own QMD, CB0 and SASS regions in this VAS, staged right
 * after the channel is up. */
static int compute_channel_up(mc_ctx_t *ctx, mc_vas_t slot) {
    struct mc_compute_extras *ex = &ctx->ext->compute[slot];
    const mc_arch_kernels_t *kernels = mc__kernels_for(ctx->arch);

    if (mc__compute_channel_init(ctx, &ex->ch, slot) != 0) {
        return -1;
    }

    if (compute_module_init(ctx, slot, &ex->module, kernels->store_dword.bytes,
                            kernels->store_dword.len) != 0) {
        return -1;
    }

    /* Stage sm_owner only where the architecture ships it.  Ampere, Ada and GA10x have
     * no sm_owner cubin: that kernel ends in a BAR1 doorbell write they have no aperture
     * for.  Staging it there would hand a nullptr blob to a memcpy, which is undefined
     * even at length 0, and would allocate regions for a kernel that can never run.
     *
     * ex->sm_owner_module stays zeroed, which compute_module_fini already tolerates.
     * Nothing reaches it: MC_FEAT_XFER_SM is withheld wherever the blob is absent. */
    if (kernels->sm_owner.bytes != nullptr && kernels->sm_owner.len != 0) {
        if (compute_module_init(ctx, slot, &ex->sm_owner_module, kernels->sm_owner.bytes,
                                kernels->sm_owner.len) != 0) {
            return -1;
        }
    }

    return 0;
}

/* Drain the channel first, so no kernel can still dereference the QMD, CB0 or
 * SASS regions, then free the modules in reverse-init order. */
static void compute_channel_down(mc_ctx_t *ctx, mc_vas_t slot) {
    struct mc_compute_extras *ex = &ctx->ext->compute[slot];

    mc__compute_channel_fini(ctx, &ex->ch);
    compute_module_fini(ctx, slot, &ex->sm_owner_module);
    compute_module_fini(ctx, slot, &ex->module);
    memset(ex, 0, sizeof(*ex));
}

/* The sysmem carrier's copy channel and compute channel, then the FB carrier's
 * channels:
 * HOST_DMA (host-author CE on FB-resident PB), SM_VICTIM_DMA (CE channel
 * reserved as the SM author's victim) and COMPUTE.  The two CE channels reuse
 * the same non-GRCE LCE engine type as the UVM channel; Hopper allows several
 * channels per engine. */
static int ext_channels_up(mc_ctx_t *ctx, NvU32 lce_engine_type) {
    /* The CE doorbell demo reads its token cell (experimental/doorbell.c). */
    if (mc_feature_supported(ctx, MC_FEAT_CARRIER_SYSMEM) &&
        mc__dma_channel_init(ctx, &ctx->ext->sysmem_dma, MC_VAS_SYSMEM_CARRIER, lce_engine_type,
                             MC_DMA_TOKEN_CELL) != 0) {
        return -1;
    }

    if (mc_feature_supported(ctx, MC_FEAT_COMPUTE_LAUNCH) &&
        compute_channel_up(ctx, MC_VAS_SYSMEM_CARRIER) != 0) {
        return -1;
    }

    if (mc_feature_supported(ctx, MC_FEAT_CARRIER_FB)) {
        if (mc__dma_channel_init(ctx, &ctx->ext->fb_dma, MC_VAS_FB_CARRIER, lce_engine_type,
                                 MC_DMA_TOKEN_CELL) != 0) {
            return -1;
        }

        /* The victim's own release cell is in FB; the SM-author path polls a
         * sysmem one instead (experimental/sm_owner.c). */
        if (mc__dma_channel_init(ctx, &ctx->ext->fb_victim, MC_VAS_FB_CARRIER, lce_engine_type,
                                 MC_DMA_TOKEN_CELL | MC_DMA_SYSMEM_SEMA) != 0) {
            return -1;
        }

        if (mc_feature_supported(ctx, MC_FEAT_COMPUTE_LAUNCH) &&
            compute_channel_up(ctx, MC_VAS_FB_CARRIER) != 0) {
            return -1;
        }
    }

    return 0;
}

/* Reverse dependency order: the FB carrier first (its compute channel may still
 * be authoring submissions to its SM_VICTIM_DMA), then the sysmem carrier's
 * compute channel and its copy channel.  Each *_fini drains and disables its
 * channel before anything it maps goes. */
static void ext_channels_down(mc_ctx_t *ctx) {
    if (ctx->ext == nullptr) {
        return;
    }

    compute_channel_down(ctx, MC_VAS_FB_CARRIER);
    mc__dma_channel_fini(ctx, &ctx->ext->fb_victim);
    mc__dma_channel_fini(ctx, &ctx->ext->fb_dma);
    compute_channel_down(ctx, MC_VAS_SYSMEM_CARRIER);
    mc__dma_channel_fini(ctx, &ctx->ext->sysmem_dma);
}

/* The carrier VA spaces, FB first, once every channel in them is gone. */
static void ext_vaspaces_down(mc_ctx_t *ctx) {
    mc__va_space_fini(ctx, MC_VAS_FB_CARRIER);
    mc__va_space_fini(ctx, MC_VAS_SYSMEM_CARRIER);
}

mc_channel_t *mc__ext_host_dma(mc_ctx_t *ctx, mc_vas_t vas) {
    mc_channel_t *ch = nullptr;

    if (ctx->ext != nullptr && vas == MC_VAS_SYSMEM_CARRIER) {
        ch = &ctx->ext->sysmem_dma;
    } else if (ctx->ext != nullptr && vas == MC_VAS_FB_CARRIER) {
        ch = &ctx->ext->fb_dma;
    }

    return (ch != nullptr && ch->h_channel != 0) ? ch : nullptr;
}

/* As the context's wait for its own channels: one RM tore down runs nothing
 * more, so it is not waited for. */
static mc_status_t ext_wait_idle(mc_ctx_t *ctx) {
    static const mc_vas_t carriers[] = {MC_VAS_SYSMEM_CARRIER, MC_VAS_FB_CARRIER};
    mc_status_t first = MC_OK;

    for (size_t i = 0; i < sizeof(carriers) / sizeof(carriers[0]); i++) {
        const mc_channel_t *ch = mc__ext_host_dma(ctx, carriers[i]);
        mc_status_t rc = ch != nullptr ? mc__channel_wait(ch, ch->sema_payload) : MC_OK;

        if (first == MC_OK && ch != nullptr && mc__channel_fault_status(ch) == MC_OK) {
            first = rc;
        }
    }

    return first;
}

static void ext_fini(mc_ctx_t *ctx) {
    free(ctx->ext);
    ctx->ext = nullptr;
}

const mc_ctx_ext_t mc__ctx_ext = {
    .vaspaces_up = ext_vaspaces_up,
    .channels_up = ext_channels_up,
    .channels_down = ext_channels_down,
    .vaspaces_down = ext_vaspaces_down,
    .allocs_down = mc__carrier_reap,
    .fini = ext_fini,
    .wait_idle = ext_wait_idle,
};
