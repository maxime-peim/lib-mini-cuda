/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/carrier_vas.c — the carrier VA spaces the research paths'
 * channels and carrier allocations are mapped into.
 *
 * A carrier VAS is a plain FERMI_VASPACE_A.  Each mapped resource gets its own
 * NV50_MEMORY_VIRTUAL carrier, sized to the resource, as in libcuda; RM picks the
 * GPU VA.  A carrier's host buffers are kernel-placed (target nullptr), since the
 * carrier maps them and their CPU address need not equal their GPU VA.  The
 * device's own FERMI VA spaces are made once per GPU by mc_driver_init
 * (gpu/init.c), as libcuda does at cuInit.
 */

#include "experimental/carrier_vas.h"

#include "base/limits.h"
#include "base/log.h"
#include "base/page.h"
#include "context/context.h"
#include "driver/rm.h"
#include "experimental/ext.h"

#include <nvtypes.h>

#include <nvos.h> /* NV_VASPACE_ALLOCATION_FLAGS_* */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ── Carrier VAS: creation and teardown ───────────────────────────────────── */

/* Shared init core for both carrier kinds.  Allocates the FERMI VAS only; the
 * per-resource carriers are added on demand by mc__va_space_dma_map_resource.
 *
 * The caller picks the mc_ext.vas[] slot.  The kind comes along so every later
 * kind-aware site (channel-core bring-up, teardown, dispatch) can tell FB from
 * sysmem. */
static int va_space_init_carrier_kind(mc_ctx_t *ctx, mc_vas_t slot, mc_va_space_kind_t kind,
                                      const char *label) {
    mc_va_space_t *vas = &ctx->ext->vas[slot];

    vas->kind = kind;
    /* Not externally owned: NV04_MAP_MEMORY_DMA refuses to map into one. */
    if (mc__rm_alloc_vaspace(ctx->ctl_fd, ctx->arch->cls.vaspace, ctx->h_client, ctx->h_device, 0,
                             &vas->h_vaspace) != NV_OK) {
        return -1;
    }

    vas->carrier_count = 0;
    MC_DEBUG_LOG("%s VAS: h_vaspace=0x%x (per-resource carriers allocated lazily)", label,
                 vas->h_vaspace);
    return 0;
}

int mc__va_space_init_carrier(mc_ctx_t *ctx) {
    return va_space_init_carrier_kind(ctx, MC_VAS_SYSMEM_CARRIER, MC_VAS_KIND_CARRIER,
                                      "sysmem-carrier");
}

int mc__va_space_init_carrier_fb(mc_ctx_t *ctx) {
    return va_space_init_carrier_kind(ctx, MC_VAS_FB_CARRIER, MC_VAS_KIND_CARRIER_FB, "fb-carrier");
}

/* Undo one carrier: NVOS47-unmap it from its source, then free its handle.  The
 * source hMemory belongs to the caller, so it is not freed here. */
static void carrier_destroy(mc_ctx_t *ctx, const mc_resource_carrier_t *rc, const char *label) {
    if (rc->gpu_va) {
        mc__rm_unmap_memory_dma(ctx->ctl_fd, ctx->h_client, ctx->h_device, rc->h_carrier, rc->h_mem,
                                rc->gpu_va);
    }

    if (rc->h_carrier) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, rc->h_carrier, label);
    }
}

/* ── Carrier VAS: per-resource mappings ──────────────────────────────────── */

/* Per-resource NV50 carrier allocation + NVOS46.  libcuda's shape: one
 * NV50_MEMORY_VIRTUAL per source hMemory, sized to the source,
 * NV04_MAP_MEMORY_DMA with dmaOffset=0 (RM picks the GPU VA).  Returns the
 * RM-chosen GPU VA, or 0 on failure.
 *
 * The carrier is recorded in vas->carriers[], so teardown can unmap and free it.
 * The caller still owns h_mem; this helper does not free it on failure. */
NvU64 mc__va_space_dma_map_resource(mc_ctx_t *ctx, mc_va_space_t *vas, NvHandle h_mem, NvU64 size) {
    NvHandle h_carrier;
    NvU64 gpu_va;

    if (vas == nullptr || !mc__va_space_kind_is_carrier(vas->kind)) {
        return 0;
    }

    if (size == 0 || h_mem == 0) {
        return 0;
    }

    if (vas->carrier_count >= MC_VAS_CARRIER_MAX) {
        MC_ERROR_LOG("mc__va_space_dma_map_resource: carrier table full "
                     "(%d entries, increase MC_VAS_CARRIER_MAX)",
                     vas->carrier_count);
        return 0;
    }

    /* RM rejects sub-page sizes, so round the carrier up to one 4 KiB MMU page. */
    NvU64 carrier_size = (size + 0xFFFULL) & ~0xFFFULL;
    if (mc__rm_alloc_virtual_memory(ctx->ctl_fd, ctx->h_client, ctx->h_device, vas->h_vaspace,
                                    carrier_size, &h_carrier, nullptr) != NV_OK) {
        return 0;
    }

    /* dmaOffset=0 → RM picks the GPU VA from the carrier's range. */
    if (mc__rm_map_memory_dma(ctx->ctl_fd, ctx->h_client, ctx->h_device, h_carrier, h_mem, 0, size,
                              0, &gpu_va) != NV_OK) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, h_carrier,
                           "carrier_rollback");
        return 0;
    }

    vas->carriers[vas->carrier_count++] = (mc_resource_carrier_t){
        .h_carrier = h_carrier,
        .h_mem = h_mem,
        .gpu_va = gpu_va,
        .size = size,
    };
    return gpu_va;
}

/* Release the per-resource carrier(s) mapping `h_mem` into `vas`, and compact the
 * table.  The caller invokes this before freeing h_mem (channel teardown), so the
 * NVOS47 still has a valid source object.  Cost is O(carrier_count), at most
 * MC_VAS_CARRIER_MAX. */
void mc__va_space_release_carrier(mc_ctx_t *ctx, mc_va_space_t *vas, NvHandle h_mem) {
    int i;
    int j;

    if (ctx == nullptr || vas == nullptr) {
        return;
    }

    if (ctx->ctl_fd < 0 || ctx->h_client == 0) {
        return;
    }

    if (h_mem == 0) {
        return;
    }

    if (!mc__va_space_kind_is_carrier(vas->kind)) {
        return;
    }

    for (i = 0; i < vas->carrier_count;) {
        mc_resource_carrier_t *rc = &vas->carriers[i];
        if (rc->h_mem != h_mem) {
            i++;
            continue;
        }

        carrier_destroy(ctx, rc, "vas.carrier_release");

        /* Shift the survivors down.  The slot we compact into is checked next:
         * it may match too, which is cheap to handle. */
        for (j = i + 1; j < vas->carrier_count; j++) {
            vas->carriers[j - 1] = vas->carriers[j];
        }

        vas->carrier_count--;
    }
}

/* Allocate `size` bytes of sysmem (cached, or write-combined), map it into the
 * carrier VAS, and return the GPU VA with the hMemory and the CPU pointer.  The
 * caller stores the triple wherever it needs it; this helper does not track the
 * allocation.  Returns 0 and leaves the outputs untouched on failure.
 *
 * The host placement is the kernel's (target nullptr), as the carrier maps it. */
static NvU64 va_space_alloc_sysmem(mc_ctx_t *ctx, mc_va_space_t *vas, NvU64 size,
                                   bool write_combined, NvHandle *out_h_mem, void **out_cpu) {
    NvU64 gpu_va;
    NvHandle h_mem;
    void *cpu = nullptr;
    NV_STATUS st;

    if (vas == nullptr || !mc__va_space_kind_is_carrier(vas->kind)) {
        return 0;
    }

    if (size == 0) {
        return 0;
    }

    if (write_combined) {
        st = mc__rm_alloc_sysmem_wc_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device,
                                       size, nullptr, &h_mem, &cpu);
    } else {
        st = mc__rm_alloc_sysmem_at(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_device, size,
                                    nullptr, &h_mem, &cpu);
    }

    if (st != NV_OK) {
        return 0;
    }

    gpu_va = mc__va_space_dma_map_resource(ctx, vas, h_mem, size);
    if (!gpu_va) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, h_mem, "scratch_rollback");
        return 0;
    }

    *out_h_mem = h_mem;
    *out_cpu = cpu;
    return gpu_va;
}

/* Cached sysmem, for buffers the host reads back.  See mc__rm_alloc_sysmem_at for why
 * cached is the default. */
NvU64 mc__va_space_alloc_scratch(mc_ctx_t *ctx, mc_va_space_t *vas, NvU64 size, NvHandle *out_h_mem,
                                 void **out_cpu) {
    return va_space_alloc_sysmem(ctx, vas, size, /*write_combined=*/false, out_h_mem, out_cpu);
}

/* Write-combined sysmem, for control-plane regions the host writes and the GPU reads:
 * semaphores, token cells, QMD / CB0 / SASS images. */
NvU64 mc__va_space_alloc_scratch_wc(mc_ctx_t *ctx, mc_va_space_t *vas, NvU64 size,
                                    NvHandle *out_h_mem, void **out_cpu) {
    return va_space_alloc_sysmem(ctx, vas, size, /*write_combined=*/true, out_h_mem, out_cpu);
}

/* Vidmem has no CPU alias, so the caller gets an hMemory (to free) and a GPU VA (to
 * use in submissions).  RM picks the vidmem page size from the allocation size: 64 KiB
 * for small allocations, 2 MiB for large ones, and the GPU VA must match it.  The
 * per-resource carrier lets RM place the VA, so the caller's align is not used. */
NvU64 mc__va_space_alloc_vidmem(mc_ctx_t *ctx, mc_va_space_t *vas, NvU64 size,
                                NvHandle *out_h_mem) {
    NvU64 gpu_va;
    NvHandle h_mem;

    if (vas == nullptr || !mc__va_space_kind_is_carrier(vas->kind)) {
        return 0;
    }

    if (size == 0 || out_h_mem == nullptr) {
        return 0;
    }

    if (mc__rm_alloc_vidmem(ctx->ctl_fd, ctx->h_client, ctx->h_device, size,
                            ctx->arch->lay.vidmem_align_bytes, &h_mem, nullptr) != NV_OK) {
        return 0;
    }

    gpu_va = mc__va_space_dma_map_resource(ctx, vas, h_mem, size);
    if (!gpu_va) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, h_mem, "vidmem_rollback");
        return 0;
    }

    *out_h_mem = h_mem;
    return gpu_va;
}

void mc__va_space_fini(mc_ctx_t *ctx, mc_vas_t id) {
    mc_va_space_t *vas;
    int i;

    if (ctx->ext == nullptr || ctx->ctl_fd < 0 || ctx->h_client == 0) {
        return;
    }

    vas = &ctx->ext->vas[id];

    if (mc__va_space_kind_is_carrier(vas->kind)) {
        /* Walk the carriers in reverse alloc order.  The source hMemory belongs to
         * the caller of mc__va_space_dma_map_resource, and channel_free_core has
         * already freed it, so only the carriers themselves are ours. */
        for (i = vas->carrier_count - 1; i >= 0; i--) {
            carrier_destroy(ctx, &vas->carriers[i], "vas.carrier");
        }

        vas->carrier_count = 0;
    }

    if (vas->h_vaspace) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, vas->h_vaspace,
                           "vas.h_vaspace");
    }

    memset(vas, 0, sizeof(*vas));
}
