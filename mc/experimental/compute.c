/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/compute.c — demo-specific compute-kernel launch path.
 *
 * Hand-rolled SM-thread launch of mc_doorbell_kernel
 * (`*dst = token`) plus the chain-of-evidence variant that uses it
 * to ring primary's BAR1 doorbell.  These are bound tightly to one
 * specific embedded SASS (1×1×1 grid, hard-coded register count,
 * fixed CB0 layout) — they live here rather than in channel/ so the
 * channel-management library stays general and the kernel-launch code can
 * grow independently.
 *
 * Library-internal: includes the internal headers.  Compiled into libmc.so
 * alongside the other library sources (mc/CMakeLists.txt); not exposed as a
 * separate public surface.
 */

#define _GNU_SOURCE
#include "arch/hopper/qmd_v04.h"
#include "base/log.h"
#include "channel/pool.h"
#include "channel/submit.h"
#include "channel/sync.h"
#include "context/context.h"
#include "driver/rm.h"
#include "experimental/cbuf.h"
#include "experimental/ext.h"
#include "experimental/wait.h"
#include "hal/methods.h"
#include "memory/alloc.h"

#include <mc/mc_experimental.h>

#include <nvtypes.h>

#include <class/cla06fsubch.h> /* NVA06F_SUBCHANNEL_COMPUTE */
#include <class/clc36f.h>      /* NVC36F_DMA_INCR_* (header-encoding macros) */
#include <class/clc7c0.h>      /* HOPPER-inherited compute methods */
#include <class/clc86f.h>      /* NVC86F_SET_OBJECT */
#include <class/clcbc0.h>      /* HOPPER_COMPUTE_A class id */
#include <nvmisc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* mc_compute_doorbell_kernel — submit the embedded mc_doorbell_kernel
 * SASS on the compute channel.  See mc.h for the full contract. */
mc_status_t mc_compute_doorbell_kernel(mc_ctx_t *ctx, uint64_t dst_gpu_va, uint32_t token) {
    MC_CTX_GUARD(ctx);
    mc_channel_t *ch;
    struct mc_compute_extras *ex;
    struct mc_compute_module *mod;
    uint32_t *pb;
    uint32_t *pb_end;
    uint32_t payload;

    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    ch = &ctx->ext->compute[MC_VAS_SYSMEM_CARRIER].ch;
    if (ch == nullptr || !ch->h_channel) {
        return MC_EINTERNAL;
    }

    ex = &ctx->ext->compute[MC_VAS_SYSMEM_CARRIER];
    mod = &ex->module;

    /* Build the QMD from a zero-initialized buffer NVK-style: only
     * the fields `nak::qmd::Qmd4_0::fill_qmd` sets.  See
     * arch/hopper/qmd_v04.h for the setter list.  Single-thread (1,1,1)
     * grid; 8 GPRs (SASS uses up to R5); no SLM/SMEM/barriers.  CB0
     * binds the kernel argument tuple. */
    struct mc_launch_desc launch = {
        .prog_gpu_va = mod->sass_gpu_va,
        .register_count = 8,
        .cb0_gpu_va = mod->cb0_gpu_va,
        .cb0_bytes = mc__cb0_alloc_bytes(ch->arch),
        .grid = {1, 1, 1},
        .block = {1, 1, 1},
    };
    ch->arch->compute->build_qmd(mod->qmd_cpu, &launch);

    /* CB0: zero-init, then write only the kernel-argument dwords the SASS
     * actually reads.  Where those sit is per-architecture (sm_90 puts them
     * at 0x210, sm_80 at 0x160), so the offsets come from the compute ops. */
    mc__cb0_init(ch->arch, mod->cb0_cpu);
    mc__cb0_set_args(ch->arch, mod->cb0_cpu, dst_gpu_va, token);

    if (mc__debug()) {
        /* Dump the patched QMD's pointer-bearing fields.  Field offsets
         * derived from clcbc0qmd.h V04 MW(hi:lo) ranges:
         *   PROGRAM_ADDRESS_LOWER  MW(1247:1216) → byte 0x98 (dword 38)
         *   PROGRAM_ADDRESS_UPPER  MW(1272:1248) → byte 0x9c (dword 39)
         *   CB0_VALID(0)           bit 416        → byte 0x34 bit 0
         *   CB0_ADDR_LOWER_S6(0)   MW(1567:1536) → byte 0xc0 (dword 48)
         *   CB0_ADDR_UPPER+SIZE(0) MW(1599:1568) → byte 0xc4 (dword 49) */
        uint32_t *q = (uint32_t *)mod->qmd_cpu;
        fprintf(stderr,
                "[mc] DEBUG: mc_compute_doorbell:"
                " qmd_va=0x%llx sass_va=0x%llx cb0_va=0x%llx"
                " dst_va=0x%llx token=0x%x\n"
                "[mc] DEBUG: qmd patched fields (NVK style):\n"
                "  off=0x034 (CB_VALID): 0x%08x\n"
                "  off=0x098 (PROG_LO):  0x%08x\n"
                "  off=0x09c (PROG_HI):  0x%08x\n"
                "  off=0x0c0 (CB0_LO):   0x%08x\n"
                "  off=0x0c4 (CB0_UP+SZ):0x%08x\n",
                (unsigned long long)mod->qmd_gpu_va, (unsigned long long)mod->sass_gpu_va,
                (unsigned long long)mod->cb0_gpu_va, (unsigned long long)dst_gpu_va, token,
                q[0x034 / 4], q[0x098 / 4], q[0x09c / 4], q[0x0c0 / 4], q[0x0c4 / 4]);
    }

    /* Build the pushbuffer.  First call: setup methods + launch.
     * Subsequent calls: launch only. */
    pb = mc__channel_begin(ch, &payload);
    if (pb == nullptr) {
        return mc__channel_fault_status(ch);
    }

    if (!ex->setup_done) {
        pb = mc__compute_write_setup(ch->arch, MC_CARRIER_LMEM_WINDOW, MC_CARRIER_SMEM_WINDOW, pb);
        ex->setup_done = true;
    }

    /* invalidate_caches = false: every caller of this path passes identical
     * CB0 arguments on every launch (dst_va is the constant doorbell address
     * and token is the constant work-submit token), so the SM's constant cache
     * returning a prior launch's bytes is harmless here. */
    pb_end =
        mc__compute_write_launch(ch->arch, pb, mod->qmd_gpu_va, ch->sema_gpu_va, payload, false);
    return mc__channel_run(ch, pb_end, ctx->vf_doorbell);
}

mc_status_t mc_compute_get_scratch(mc_ctx_t *ctx, volatile uint32_t **cpu_ptr, uint64_t *gpu_va) {
    MC_CTX_GUARD(ctx);
    /* Trivial getter over the dedicated host-visible scratch dword that
     * mc_compute_module_init allocates and maps into the carrier VAS.
     * The dword has its own RM hMemory and GPU MMU PTE; the carrier
     * VAS owns both for the lifetime of the compute channel. */
    const struct mc_compute_module *mod;
    mc_channel_t *cmp;

    if (ctx == nullptr || cpu_ptr == nullptr || gpu_va == nullptr) {
        return MC_EINVAL;
    }

    cmp = &ctx->ext->compute[MC_VAS_SYSMEM_CARRIER].ch;
    if (cmp == nullptr || !cmp->h_channel) {
        return MC_EINTERNAL;
    }

    mod = &ctx->ext->compute[MC_VAS_SYSMEM_CARRIER].module;

    if (mod->scratch_cpu == nullptr || mod->scratch_gpu_va == 0) {
        return MC_EINTERNAL;
    }

    *cpu_ptr = mod->scratch_cpu;
    *gpu_va = mod->scratch_gpu_va;
    return MC_OK;
}

/* ── SM-thread-rung copy ───────────────────────────────────────────
 * Same chain-of-evidence as mc_memcpy_gpu_doorbell_ce, but the
 * GPU-issued BAR1 doorbell write is performed by an SM thread of
 * mc_doorbell_kernel rather than by the DMA channel's CE LAUNCH_DMA.
 * No copy engine is involved in the doorbell ring — just a single
 * warp's STG.E.STRONG.SYS to a GPU-mapped BAR1 page.
 *
 * Direction is inferred from which user pointer was returned by
 * mc_malloc_host vs mc_malloc_device (the chain primary is the default
 * stream's copy channel).
 *
 * Both timeouts (compute sema then UVM-channel sema) are charged
 * against the same wall-clock budget so a wedged UVM channel can't
 * hide behind the compute kernel having succeeded.
 */
mc_status_t mc_memcpy_gpu_doorbell_sm(mc_ctx_t *ctx, void *dst, const void *src, size_t n) {
    MC_CTX_GUARD(ctx);
    const mc_alloc_t *src_slot;
    const mc_alloc_t *dst_slot;
    mc_channel_t *prim;
    mc_channel_t *dma;
    mc_channel_t *cmp;
    NvU64 dbell_gpu_va;
    uint32_t *pb;
    uint32_t *pb_end;
    uint32_t prim_payload;
    mc_status_t rc;

    if (ctx == nullptr || dst == nullptr || src == nullptr) {
        return MC_EINVAL;
    }

    if (n == 0 || n > MC_MAX_TRANSFER_SIZE) {
        return MC_EINVAL;
    }

    /* Same alloc-table validation as mc_memcpy_gpu_doorbell_ce / mc_memcpy:
     * both pointers must come from mc_malloc_* on this ctx, and the
     * chain primary is the pool's copy channel. */
    src_slot = mc__alloc_table_lookup(ctx, src);
    dst_slot = mc__alloc_table_lookup(ctx, dst);
    if (src_slot == nullptr || dst_slot == nullptr) {
        MC_WARN_LOG("mc_memcpy_gpu_doorbell_sm: src=%p dst=%p — at least one "
                    "pointer not in alloc table; both must come from mc_malloc_* "
                    "on this ctx",
                    src, dst);
        return MC_EINVAL;
    }

    if (src_slot->size < n || dst_slot->size < n) {
        MC_WARN_LOG("mc_memcpy_gpu_doorbell_sm: transfer size %zu exceeds buffer "
                    "(src=%llu, dst=%llu)",
                    n, (unsigned long long)src_slot->size, (unsigned long long)dst_slot->size);
        return MC_EINVAL;
    }

    dbell_gpu_va = ctx->ext->dbell_gpu_va[MC_VAS_SYSMEM_CARRIER];

    dma = &ctx->ext->sysmem_dma;
    cmp = &ctx->ext->compute[MC_VAS_SYSMEM_CARRIER].ch;
    if (dma == nullptr || !dma->h_channel || !dbell_gpu_va) {
        return MC_EINTERNAL;
    }

    if (cmp == nullptr || !cmp->h_channel) {
        return MC_EINTERNAL;
    }

    prim = ctx->pool != nullptr ? mc__pool_copy(ctx->pool, 0, 0) : nullptr;
    if (prim == nullptr) {
        return MC_EINTERNAL;
    }

    /* Arm primary's submission: pushbuffer, GPFIFO entry and USERD GPPut,
     * but no doorbell -- the compute kernel below rings it. */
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

    /* Launch the compute kernel.  Its STG.E.STRONG.SYS writes the UVM
     * channel's work_submit_token to (carrier-VAS dbell_gpu_va + 0x90)
     * — the exact MMIO address the host would write to ring the UVM
     * channel.
     *
     * mc_compute_doorbell_kernel returns only after the kernel's
     * release semaphore fires, which (per SET_REPORT_SEMAPHORE_D
     * _FLUSH_DISABLE = _FALSE) waits for L2 flush — therefore the
     * doorbell write has physically reached BAR1 by the time we
     * return. */
    rc = mc_compute_doorbell_kernel(ctx, dbell_gpu_va + ctx->arch->lay.vf_doorbell_offset,
                                    prim->work_submit_token);
    if (rc != MC_OK) {
        return rc;
    }

    /* The GPU rings prim; if it never does, prim never faults either. */
    return mc__channel_wait_for(prim, prim_payload, MC_TIMEOUT_MS);
}
