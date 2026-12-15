/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/features.c — the research features an architecture can
 * provide (mc__features_research, declared by gpu/feature.h for
 * gpu/feature.c), from its capabilities and its embedded kernels
 * (experimental/kernels.h).  Kept apart from the kernel table so a unit test
 * can give it kernels of its own.
 */

#include "experimental/features.h"

#include "experimental/kernels.h"

#include <mc/mc.h>
#include <mc/mc_experimental.h>

#include <stdint.h>

#define RESEARCH_FIRST 32u
static_assert(MC_FEAT_CARRIER_SYSMEM == RESEARCH_FIRST, "mc_experimental.h numbers from 32");
static_assert(MC_FEAT_CE_DOORBELL_RING < MC_FEAT_LIMIT, "MC_FEAT_BIT fits a uint64_t");

struct research_feature {
    const char *name;
    uint64_t depends; /* features that must also be available */
};

static const struct research_feature g_research[] = {
    [MC_FEAT_CARRIER_SYSMEM - RESEARCH_FIRST] = {"carrier_sysmem", 0},
    [MC_FEAT_CARRIER_FB - RESEARCH_FIRST] = {"carrier_fb", 0},
    [MC_FEAT_COMPUTE_LAUNCH - RESEARCH_FIRST] = {"compute_launch",
                                                 MC_FEAT_BIT(MC_FEAT_CARRIER_SYSMEM)},
    /* SM-authored submission runs a compute kernel that writes another
     * channel's doorbell, so it needs both compute and the doorbell path. */
    [MC_FEAT_XFER_SM - RESEARCH_FIRST] = {"xfer_sm", MC_FEAT_BIT(MC_FEAT_COMPUTE_LAUNCH) |
                                                         MC_FEAT_BIT(MC_FEAT_CE_DOORBELL_RING)},
    [MC_FEAT_CE_DOORBELL_RING - RESEARCH_FIRST] = {"ce_doorbell_ring",
                                                   MC_FEAT_BIT(MC_FEAT_CARRIER_SYSMEM)},
};

const char *mc__feature_research(unsigned f, uint64_t *depends) {
    *depends = 0;
    if (f < RESEARCH_FIRST || f - RESEARCH_FIRST >= sizeof(g_research) / sizeof(g_research[0])) {
        return nullptr;
    }

    *depends = g_research[f - RESEARCH_FIRST].depends;
    return g_research[f - RESEARCH_FIRST].name;
}

static bool has(const mc_kernel_blob_t *blob) {
    return blob->bytes != nullptr && blob->len != 0;
}

uint64_t mc__features_research(const mc_arch_desc_t *arch) {
    const mc_arch_kernels_t *k = mc__kernels_for(arch);
    /* The sysmem carrier needs nothing but a channel. */
    uint64_t avail = MC_FEAT_BIT(MC_FEAT_CARRIER_SYSMEM);

    /* Everything that rings a doorbell from the GPU needs a BAR1-mapped
     * usermode aperture to install a PTE against.  Ampere and Ada have no
     * such aperture -- the class takes no parameters and there is no
     * bBar1Mapping concept -- so these are permanently unavailable there,
     * regardless of driver. */
    if (arch->cap.usermode_bar1_capable) {
        avail |= MC_FEAT_BIT(MC_FEAT_CE_DOORBELL_RING) | MC_FEAT_BIT(MC_FEAT_CARRIER_FB);
    }

    /* The carrier compute channels need a QMD builder and a kernel to launch:
     * compute_launch means "can launch a kernel", and that needs the
     * store-dword bytes.  That blob is not a doorbell kernel: every
     * architecture with compute carries it, including those that can never
     * ring one. */
    if (arch->compute != nullptr && has(&k->store_dword)) {
        avail |= MC_FEAT_BIT(MC_FEAT_COMPUTE_LAUNCH);
    }

    /* SM-authored submission runs a specific compiled kernel.  SASS does not
     * port across SM versions, so a backend without a cubin for it cannot
     * offer the feature no matter what else it supports -- and a backend
     * being written before its cubin exists is a normal intermediate state,
     * not an error. */
    if (arch->compute != nullptr && has(&k->sm_owner)) {
        avail |= MC_FEAT_BIT(MC_FEAT_XFER_SM);
    }

    return avail;
}
