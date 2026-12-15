/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/carrier_vas.h — the research paths' carrier VA spaces,
 * implemented by experimental/carrier_vas.c and held in struct mc_ext.
 */
#ifndef MC_EXPERIMENTAL_CARRIER_VAS_H
#define MC_EXPERIMENTAL_CARRIER_VAS_H

#include <mc/mc.h>
#include <mc/mc_experimental.h>

#include <nvtypes.h>

/* ── Carrier VA spaces ───────────────────────────────────────────────────
 * A carrier is a plain FERMI_VASPACE_A, outside UVM, wrapping one
 * NV50_MEMORY_VIRTUAL per mapped resource, which NV04_MAP_MEMORY_DMA installs
 * PTEs into directly, including the BAR1 doorbell PTE.  Two kinds: the
 * sysmem carrier keeps its channels' resources in sysmem, the FB carrier in
 * vidmem.  The context's own VA space is the GPU's UVM one (gpu/init.c).
 */
typedef enum {
    MC_VAS_KIND_NONE,       /* not brought up */
    MC_VAS_KIND_CARRIER,    /* per-resource NV50_MEMORY_VIRTUAL; sysmem channel resources */
    MC_VAS_KIND_CARRIER_FB, /* per-resource NV50_MEMORY_VIRTUAL; FB (BAR1-aliased) resources */
} mc_va_space_kind_t;

/* True for either carrier kind.  Used by helpers
 * (mc__va_space_dma_map_resource, mc__va_space_release_carrier,
 * doorbell-PTE install, channel-core bring-up) that share machinery
 * across the two carrier flavours. */
static inline bool mc__va_space_kind_is_carrier(mc_va_space_kind_t k) {
    return k == MC_VAS_KIND_CARRIER || k == MC_VAS_KIND_CARRIER_FB;
}

/* One per-resource carrier record.  libcuda allocates a fresh
 * NV50_MEMORY_VIRTUAL per source hMemory, sized exactly to the
 * resource, with NV04_MAP_MEMORY_DMA(dmaOffset=0) — RM picks the GPU
 * VA from the FERMI VAS's heap.  We track each (h_carrier, h_mem,
 * gpu_va) so teardown can NVOS47-unmap and free both handles. */
typedef struct {
    NvHandle h_carrier; /* NV50_MEMORY_VIRTUAL */
    NvHandle h_mem;     /* source hMemory (informational) */
    NvU64 gpu_va;       /* RM-chosen GPU VA from the NVOS46 */
    NvU64 size;         /* mapped length */
} mc_resource_carrier_t;

/* Per-VAS carrier-table capacity.  Sized for the worst case (FB-carrier
 * VAS): 2 modules × 4 buffers + 3 channels × 3 core buffers + token +
 * doorbell + N user allocs.  64 covers everything mc allocates
 * today plus a few dozen user buffers; if the user blows through this
 * the error is loud rather than a silent overwrite. */
#define MC_VAS_CARRIER_MAX 64

/* One carrier VA space and what is mapped into it.  Its channels are held by
 * struct mc_ext; it does not know them. */
typedef struct mc_va_space {
    mc_va_space_kind_t kind;
    NvHandle h_vaspace; /* FERMI_VASPACE_A handle */

    /* Per-resource carriers — libcuda's shape (one NV50_MEMORY_VIRTUAL
     * per source hMemory, sized to the source).  Populated lazily by
     * mc__va_space_dma_map_resource; freed in reverse order by
     * mc__va_space_fini. */
    mc_resource_carrier_t carriers[MC_VAS_CARRIER_MAX];
    int carrier_count;
} mc_va_space_t;

/* ── Carrier VAS ─────────────────────────────────────────────────────────── */

/* Create the sysmem-carrier and FB-carrier VAS in ctx->ext (FERMI_VASPACE_A,
 * not externally owned, since NV04_MAP_MEMORY_DMA refuses one that is).
 * Returns 0 or -1. */
int mc__va_space_init_carrier(mc_ctx_t *ctx);
int mc__va_space_init_carrier_fb(mc_ctx_t *ctx);

/* DMA-map an existing hMemory into `vas` via libcuda's per-resource
 * carrier shape: allocate a fresh NV50_MEMORY_VIRTUAL sized to the
 * source, NV04_MAP_MEMORY_DMA with dmaOffset=0, return RM-chosen GPU
 * VA.  Records the carrier in vas->carriers[] for teardown.  Returns
 * 0 on failure. */
NvU64 mc__va_space_dma_map_resource(mc_ctx_t *ctx, mc_va_space_t *vas, NvHandle h_mem, NvU64 size);

/* Release the per-resource carrier mapping `h_mem` into `vas`:
 * NVOS47-unmap, NV01_FREE the carrier handle, and remove the entry
 * from vas->carriers[].  Used by channel teardown to detach a
 * channel's carriers BEFORE freeing the channel's h_mem (NVOS47 on a
 * freed h_mem returns INVALID_OBJECT_HANDLE).  No-op if h_mem isn't
 * tracked in this VAS.  Multiple matching entries (shouldn't happen
 * but cheap to handle) are all released. */
void mc__va_space_release_carrier(mc_ctx_t *ctx, mc_va_space_t *vas, NvHandle h_mem);

/* Allocate `size` bytes of cached sysmem in a carrier VAS, for buffers the host
 * reads back, and map it there.  Returns the GPU VA, or 0 on failure, and sets
 * *out_h_mem and *out_cpu.  The caller owns the hMemory and releases it. */
NvU64 mc__va_space_alloc_scratch(mc_ctx_t *ctx, mc_va_space_t *vas, NvU64 size, NvHandle *out_h_mem,
                                 void **out_cpu);

/* As mc__va_space_alloc_scratch, but write-combined sysmem: for control-plane
 * regions the host writes and the GPU reads (semaphores, token cells, QMD, CB0
 * and SASS images).  See mc__rm_alloc_sysmem_wc_at. */
NvU64 mc__va_space_alloc_scratch_wc(mc_ctx_t *ctx, mc_va_space_t *vas, NvU64 size,
                                    NvHandle *out_h_mem, void **out_cpu);

/* Allocate `size` bytes of vidmem and map it into a carrier VAS, returning the
 * GPU VA and setting *out_h_mem.  Vidmem has no CPU alias.  Returns 0 on failure. */
NvU64 mc__va_space_alloc_vidmem(mc_ctx_t *ctx, mc_va_space_t *vas, NvU64 size, NvHandle *out_h_mem);

/* Tear down one carrier: its per-resource carriers, then its FERMI VA space.
 * Its channels must already be gone.  A no-op on one never brought up. */
void mc__va_space_fini(mc_ctx_t *ctx, mc_vas_t id);

#endif /* MC_EXPERIMENTAL_CARRIER_VAS_H */
