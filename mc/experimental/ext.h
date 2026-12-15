/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/ext.h — the research paths' state in a context (mc_ctx_t.ext),
 * which experimental/ext.c creates and frees through the context's hooks.
 */
#ifndef MC_EXPERIMENTAL_EXT_H
#define MC_EXPERIMENTAL_EXT_H

#include "base/limits.h"
#include "channel/channel.h"
#include "experimental/carrier_vas.h"

#include <mc/mc_experimental.h>

#include <nvtypes.h>

#include <stdint.h>

/* The shader windows of a carrier compute channel.  A carrier VAS is libmc's
 * own and nothing there reaches 0x400000000 (the dma_ch carrier sits near
 * 0x120000000), so the shared window can take 4 GiB there, 4 GiB-aligned as
 * Hopper requires; the local one is NVK's constant. */
#define MC_CARRIER_SMEM_WINDOW 0x400000000ULL
#define MC_CARRIER_LMEM_WINDOW (0xffULL << 24)

/* A kernel staged for a carrier compute channel: SASS code, a CB0 image, a
 * QMD scratch region and a scratch dword, each mapped into the carrier VAS. */
struct mc_compute_module {
    NvHandle h_qmd_mem;             /* 2 MiB sysmem: QMD scratch */
    NvHandle h_cb0_mem;             /* 2 MiB sysmem: CB0 image */
    NvHandle h_sass_mem;            /* 2 MiB sysmem: SASS code */
    NvHandle h_scratch_mem;         /* BAR1-aliased vidmem scratch page */
    uint8_t *qmd_cpu;               /* 384 B QMD scratch */
    uint8_t *cb0_cpu;               /* CB0 image */
    uint8_t *sass_cpu;              /* SASS bytes */
    volatile uint32_t *scratch_cpu; /* host-readable scratch dword */
    NvU64 qmd_gpu_va;
    NvU64 cb0_gpu_va;
    NvU64 sass_gpu_va;
    NvU64 scratch_gpu_va; /* GPU VA of *scratch_cpu */
};

/* One carrier VAS's compute channel and the kernels staged for it. */
struct mc_compute_extras {
    mc_channel_t ch;
    struct mc_compute_module module;          /* mc_doorbell_kernel: 1-store SM kernel */
    struct mc_compute_module sm_owner_module; /* sm_owner_kernel: SM-authors-channel kernel */
    bool setup_done;                          /* one-time-per-channel setup? */
};

/* One allocation from mc_carrier_malloc_* (experimental/carrier.c). */
struct mc_carrier_alloc {
    void *ptr;    /* what the caller holds: a CPU VA for host memory, else the GPU VA */
    NvU64 gpu_va; /* in the carrier */
    NvU64 size;   /* whole pages */
    NvHandle h_mem;
    mc_vas_t vas;
    bool host;
};

struct mc_ext {
    /* The carrier VA spaces, by mc_vas_t (the MC_VAS_UVM slot is unused). */
    mc_va_space_t vas[MC_VAS_COUNT];

    /* The sysmem carrier's copy channel: host-authored, and the SM author's
     * victim there. */
    mc_channel_t sysmem_dma;

    /* GPU VA of the BAR1 usermode page mapped into each carrier VA space, by
     * mc_vas_t; 0 where none is.  The doorbell is at the architecture's
     * lay.vf_doorbell_offset inside it. */
    NvU64 dbell_gpu_va[MC_VAS_COUNT];

    /* Each carrier VAS's compute channel and its kernels, by mc_vas_t. */
    struct mc_compute_extras compute[MC_VAS_COUNT];

    /* The FB carrier's copy channels: the host-authored one, and the SM
     * author's victim.  On the sysmem carrier both are sysmem_dma. */
    mc_channel_t fb_dma;
    mc_channel_t fb_victim;

    /* Live carrier allocations, `carrier_len` of `carrier_cap` slots; a slot
     * with a null ptr is free. */
    struct mc_carrier_alloc *carriers;
    int carrier_len;
    int carrier_cap;
};

/* The host-authored copy channel of carrier `vas`, or null if it has none
 * brought up. */
mc_channel_t *mc__ext_host_dma(mc_ctx_t *ctx, mc_vas_t vas);

#endif /* MC_EXPERIMENTAL_EXT_H */
