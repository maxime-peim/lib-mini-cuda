/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/doorbell.c — host-authored CE-doorbell research paths.
 *
 * mc_dbell_demo_ring has the copy engine write a token to the BAR1
 * doorbell aperture through a GPU MMU PTE, and mc_memcpy_gpu_doorbell_ce
 * chains that into a real transfer.  Both are chain-of-evidence demos for
 * the doorbell path rather than part of the supported copy API.
 *
 * Moved out of the lifecycle layer so the research paths are separable
 * from the code that has to work.
 */

#define _GNU_SOURCE
#include "base/log.h"
#include "channel/pool.h"
#include "channel/submit.h"
#include "channel/sync.h"
#include "context/context.h"
#include "driver/rm.h"
#include "experimental/carrier_channel.h"
#include "experimental/carrier_vas.h"
#include "experimental/ext.h"
#include "experimental/wait.h"
#include "hal/methods.h"
#include "memory/alloc.h"

#include <mc/mc_experimental.h>

#include <nvtypes.h>

#include <class/cla06fsubch.h> /* NVA06F_SUBCHANNEL_COPY_ENGINE */
#include <class/clc36f.h>      /* NVC36F_DMA_INCR_* method headers */
#include <class/clc86f.h>      /* NVC86F_SET_OBJECT + GP entry */
#include <class/clc8b5.h>      /* HOPPER_DMA_COPY_A + methods */
#include <nvmisc.h>

#include <emmintrin.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/*
 * mc_dbell_demo_ring — submit a 4-byte CE LAUNCH_DMA on the DMA
 * channel that copies `token` from a sysmem cell into the BAR1
 * doorbell page at GPU VA (carrier VAS dbell_gpu_va + 0x90).  The CE
 * engine — not the host — issues the MMIO write.
 *
 * Method stream (mirrors mc__write_transfer_methods):
 *   SET_OBJECT      → HOPPER_DMA_COPY_A on subch 4
 *   OFFSET_IN_*     ← DMA channel's token_cell_gpu_va     (sysmem source)
 *   OFFSET_OUT_*    ← carrier vas->dbell_gpu_va + 0x90    (BAR1 destination)
 *   LINE_LENGTH_IN  ← 4 bytes
 *   SET_SEMAPHORE_* + LAUNCH_DMA(NON_PIPELINED|FLUSH_ENABLE|REL_ONE_WORD)
 *
 * The destination GPU VA resolves through the GPU MMU PTE that
 * experimental/ext.c installed via NV04_MAP_MEMORY_DMA →
 * usrmodeGetMemInterMapParams_IMPL substituting pBar1VF.  The CE's
 * write egresses through the GPU's host interface as a 4-byte PCIe
 * MWr that lands on the H100's BAR1 doorbell register.
 */
mc_status_t mc_dbell_demo_ring(mc_ctx_t *ctx, uint32_t token) {
    MC_CTX_GUARD(ctx);
    mc_channel_t *ch;
    struct mc_carrier_extras *ex;
    NvU64 dbell_gpu_va;
    uint32_t *pb;
    uint32_t *pb_end;
    uint32_t payload;

    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    ch = &ctx->ext->sysmem_dma;
    dbell_gpu_va = ctx->ext->dbell_gpu_va[MC_VAS_SYSMEM_CARRIER];
    if (ch == nullptr || !ch->h_channel || !dbell_gpu_va) {
        return MC_EINTERNAL;
    }

    ex = ch->carrier;

    /* The token cell is the copy's source, so nothing queued may still read
     * it when it is overwritten. */
    if (mc__channel_wait(ch, ch->sema_payload) != MC_OK) {
        return mc__channel_fault_status(ch);
    }

    *ex->token_cell = token;

    pb = mc__channel_begin(ch, &payload);
    if (pb == nullptr) {
        return mc__channel_fault_status(ch);
    }

    pb_end = mc__write_transfer_methods(
        ctx->arch, pb, ex->token_cell_gpu_va,             /* src: sysmem token cell */
        dbell_gpu_va + ctx->arch->lay.vf_doorbell_offset, /* dst: BAR1 +0x90 */
        4,                                                /* 4 bytes */
        ch->sema_gpu_va, payload);

    /* Two writes per submission: host's doorbell ring (kicks dma_ch's
     * PBDMA inside mc__channel_run -> mc__ring_doorbell) and the GPU-side
     * MMIO write the CE op then performs to BAR1+0x90.  The latter is
     * the point of this demo. */
    return mc__channel_run(ch, pb_end, ctx->vf_doorbell);
}

/*
 * mc_memcpy_gpu_doorbell_ce — D2H whose UVM-channel doorbell is
 * rung by the GPU's CE engine on the DMA channel, not the host.
 *
 * Chain (top to bottom is wall-clock time):
 *
 *   host:     arm UVM-channel CE pushbuffer (HBM→DRAM + sema rel)
 *             write UVM-channel GPFIFO entry
 *             advance UVM-channel USERD GPPut       ← but NO doorbell ring
 *             arm DMA-channel CE pushbuffer (token→UVM-ch doorbell GPU VA)
 *             write DMA-channel GPFIFO entry
 *             ring DMA-channel doorbell (host MMIO)
 *             poll DMA-channel sema  ╮
 *                                    │  DMA-channel CE LAUNCH_DMA writes
 *                                    │  the UVM channel's work_submit_token
 *                                    │  to the BAR1 doorbell — this is the
 *                                    │  GPU-issued ring.
 *                                    ╯
 *             DMA-channel sema fires → CE op done, doorbell write committed
 *             poll UVM-channel sema  ╮
 *                                    │  UVM channel's PBDMA, woken by the
 *                                    │  GPU-issued doorbell, runs the
 *                                    │  HBM→DRAM CE LAUNCH_DMA.
 *                                    ╯
 *             UVM-channel sema fires → bytes are in dst_host
 *
 * Verification: the caller compares dst_host with expected bytes.
 * The host did NOT ring the UVM channel's doorbell; the only path
 * that could have woken its PBDMA is the DMA-channel CE's MMIO
 * write to the BAR1 doorbell GPU VA.  No libcuda, no watchpoint
 * shadow involvement, no kernel hooks beyond what was already
 * needed for UVM + DMA mapping.
 */
mc_status_t mc_memcpy_gpu_doorbell_ce(mc_ctx_t *ctx, void *dst, const void *src, size_t n) {
    MC_CTX_GUARD(ctx);
    const mc_alloc_t *src_slot;
    const mc_alloc_t *dst_slot;
    mc_channel_t *prim;
    mc_channel_t *dma;
    struct mc_carrier_extras *dma_ex;
    NvU64 dbell_gpu_va;
    uint32_t *pb;
    uint32_t *pb_end;
    uint32_t prim_payload;
    uint32_t dma_payload;
    mc_status_t rc;

    if (ctx == nullptr || dst == nullptr || src == nullptr) {
        return MC_EINVAL;
    }

    if (n == 0 || n > MC_MAX_TRANSFER_SIZE) {
        return MC_EINVAL;
    }

    /* Direction-agnostic validation, mirroring mc_memcpy: both pointers
     * must come from mc_malloc_* on this ctx, and be large enough for n.
     * The chain primary is the pool's copy channel. */
    src_slot = mc__alloc_table_lookup(ctx, src);
    dst_slot = mc__alloc_table_lookup(ctx, dst);
    if (src_slot == nullptr || dst_slot == nullptr) {
        MC_WARN_LOG("mc_memcpy_gpu_doorbell_ce: src=%p dst=%p — at least one "
                    "pointer not in alloc table; both must come from mc_malloc_* "
                    "on this ctx",
                    src, dst);
        return MC_EINVAL;
    }

    if (src_slot->size < n || dst_slot->size < n) {
        MC_WARN_LOG("mc_memcpy_gpu_doorbell_ce: transfer size %zu exceeds buffer "
                    "(src=%llu, dst=%llu)",
                    n, (unsigned long long)src_slot->size, (unsigned long long)dst_slot->size);
        return MC_EINVAL;
    }

    prim = ctx->pool != nullptr ? mc__pool_copy(ctx->pool, 0, 0) : nullptr;
    dma = &ctx->ext->sysmem_dma;
    dbell_gpu_va = ctx->ext->dbell_gpu_va[MC_VAS_SYSMEM_CARRIER];
    if (prim == nullptr || dma == nullptr || !dma->h_channel || !dbell_gpu_va) {
        return MC_EINTERNAL;
    }

    dma_ex = dma->carrier;

    /* Arm primary's submission: pushbuffer, GPFIFO entry and USERD GPPut,
     * but no doorbell.  src/dst are the user-supplied GPU VAs in either
     * order -- the CE method stream is direction-agnostic. */
    pb = mc__channel_begin(prim, &prim_payload);
    if (pb == nullptr) {
        return mc__channel_fault_status(prim);
    }

    pb_end = mc__write_transfer_methods(ctx->arch, pb, src_slot->gpu_va, dst_slot->gpu_va,
                                        (uint32_t)n, prim->sema_gpu_va, prim_payload);
    rc = mc__channel_publish(prim, pb_end, nullptr);
    if (rc != MC_OK) {
        return rc;
    }

    /* Arm + ring the DMA channel's CE op: copy 4 bytes from
     * token_cell (pre-filled with the UVM channel's work_submit_token)
     * to dbell_gpu_va + 0x90 — the same physical BAR1 doorbell page
     * the host would write to ring the UVM channel.  When this CE op
     * executes, its MMIO write to BAR1+0x90 wakes the UVM channel's
     * PBDMA.  The cell is the CE op's source, so the DMA channel must be
     * idle before it is overwritten. */
    if (mc__channel_wait(dma, dma->sema_payload) != MC_OK) {
        return mc__channel_fault_status(dma);
    }

    *dma_ex->token_cell = prim->work_submit_token;

    pb = mc__channel_begin(dma, &dma_payload);
    if (pb == nullptr) {
        return mc__channel_fault_status(dma);
    }

    pb_end = mc__write_transfer_methods(
        ctx->arch, pb, dma_ex->token_cell_gpu_va,         /* src */
        dbell_gpu_va + ctx->arch->lay.vf_doorbell_offset, /* dst: UVM ch doorbell */
        4, dma->sema_gpu_va, dma_payload);

    /* Retiring the DMA op means its BAR1 write has committed
     * (LAUNCH_DMA's FLUSH_ENABLE). */
    rc = mc__channel_run(dma, pb_end, ctx->vf_doorbell);
    if (rc != MC_OK) {
        return rc;
    }

    /* The GPU rings prim; if it never does, prim never faults either. */
    return mc__channel_wait_for(prim, prim_payload, MC_TIMEOUT_MS);
}
