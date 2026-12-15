/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/carrier_channel.h — the research paths' channels in a carrier
 * VA space, implemented by experimental/carrier_channel.c.
 */
#ifndef MC_EXPERIMENTAL_CARRIER_CHANNEL_H
#define MC_EXPERIMENTAL_CARRIER_CHANNEL_H

#include "channel/channel.h"

#include <mc/mc_experimental.h>

#include <nvtypes.h>

/* Optional resources of a carrier DMA channel, asked for by the caller of
 * mc__dma_channel_init:
 *   MC_DMA_SYSMEM_SEMA  a sysmem release-semaphore cell the host can poll
 *                       (mc_carrier_extras.sema_sysmem_*), whatever the carrier's
 *                       aperture: posted writes from one Requester ID into
 *                       sysmem stay ordered, so it is a valid completion gate.
 *   MC_DMA_TOKEN_CELL   a 4-byte sysmem cell mapped into the carrier VAS, which
 *                       the host and the copy engine can both read and write
 *                       (mc_dma_extras.token_cell). */
#define MC_DMA_SYSMEM_SEMA (1u << 0)
#define MC_DMA_TOKEN_CELL (1u << 1)

/* A carrier channel's own state (mc_channel_t.carrier), allocated by its init
 * and freed by its fini. */
struct mc_carrier_extras {
    int vas_id;                    /* the mc_vas_t it lives in */
    unsigned flags;                /* the MC_DMA_* options it was given */
    NvHandle h_token_mem;          /* MC_DMA_TOKEN_CELL: sysmem hMemory backing the cell */
    volatile uint32_t *token_cell; /* its CPU pointer */
    NvU64 token_cell_gpu_va;       /* its GPU VA in the carrier VAS */
    /* MC_DMA_SYSMEM_SEMA: a sysmem semaphore the host polls (the FB victim's,
     * for both directions), its CPU alias and GPU VA. */
    NvHandle h_sema_sysmem_mem;
    volatile uint32_t *sema_sysmem_ptr;
    NvU64 sema_sysmem_gpu_va;
};

/* CE channel `ch` (caller-owned, zeroed) inside a carrier VAS, with the
 * optional resources `flags` (MC_DMA_*) asks for.  The fini is a no-op on a
 * channel never brought up. */
int mc__dma_channel_init(mc_ctx_t *ctx, mc_channel_t *ch, mc_vas_t slot, NvU32 lce_engine_type,
                         unsigned flags);
void mc__dma_channel_fini(mc_ctx_t *ctx, mc_channel_t *ch);

/* Compute channel inside a carrier VAS.  Its user stages the kernels it runs,
 * and frees them after mc__compute_channel_fini has drained it. */
int mc__compute_channel_init(mc_ctx_t *ctx, mc_channel_t *ch, mc_vas_t slot);
void mc__compute_channel_fini(mc_ctx_t *ctx, mc_channel_t *ch);

#endif /* MC_EXPERIMENTAL_CARRIER_CHANNEL_H */
