/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/feature.c — what this GPU, in this build, can actually do.
 *
 * Availability is DERIVED from the architecture descriptor rather than
 * declared per backend.  A backend that listed its own feature set would be a
 * second place to get it wrong: the descriptor already says whether the class
 * has a BAR1 usermode aperture and whether there is a compute builder, and
 * every feature follows from facts like those.  Adding a backend therefore
 * cannot forget to update a feature list, because there is no feature list.
 *
 * Dependencies are declared once, in the tables (the stable features' below,
 * the research ones' in experimental/features.c), and closed transitively --
 * MC_FEAT_XFER_SM needs compute, compute needs the sysmem carrier -- so a
 * feature never appears available while something it is built on is missing,
 * and requesting one requests what it is built on.
 */

#include "gpu/feature.h"

#include "base/log.h"
#include "hal/arch.h"

#include <mc/mc.h>

#include <stdint.h>

struct feature_info {
    const char *name;
    uint64_t depends; /* features that must also be available */
};

/* The stable features (mc_types.h).  The research ones are
 * experimental/features.c's (mc__feature_research). */
static const struct feature_info g_features[MC_FEAT_COUNT] = {
    [MC_FEAT_XFER_HOST] = {"xfer_host", 0},
    [MC_FEAT_HOST_REGISTER] = {"host_register", 0},
    [MC_FEAT_KERNEL_LAUNCH] = {"kernel_launch", 0},
};

/* Feature f's name, with what it depends on in *depends; nullptr when this
 * build has no feature f. */
static const char *feature(unsigned f, uint64_t *depends) {
    *depends = 0;
    if (f < MC_FEAT_COUNT) {
        *depends = g_features[f].depends;
        return g_features[f].name;
    }

#if MC_ENABLE_EXPERIMENTAL
    if (f < MC_FEAT_LIMIT) {
        return mc__feature_research(f, depends);
    }
#endif

    return nullptr;
}

const char *mc_feature_name(mc_feature_t f) {
    uint64_t depends;
    const char *name = feature((unsigned)f, &depends);

    return name != nullptr ? name : "invalid";
}

/* What the hardware and the build can provide, before anything is requested. */
uint64_t mc__features_available(const mc_arch_desc_t *arch) {
    uint64_t avail;
    unsigned pass;
    unsigned f;

    if (arch == nullptr) {
        return 0;
    }

    /* Copies and host registration need nothing beyond a channel, which every
     * supported architecture has. */
    avail = MC_FEAT_BIT(MC_FEAT_XFER_HOST) | MC_FEAT_BIT(MC_FEAT_HOST_REGISTER);

    /* Compute needs a QMD builder for this architecture.  Launching a loaded
     * cubin needs nothing else: it runs in the UVM VAS, not a carrier, and
     * brings its own code. */
    if (arch->compute != nullptr) {
        avail |= MC_FEAT_BIT(MC_FEAT_KERNEL_LAUNCH);
    }

#if MC_ENABLE_EXPERIMENTAL
    /* The carriers, the GPU-rung doorbells and the embedded kernels are the
     * research paths', so a build without them offers none of those. */
    avail |= mc__features_research(arch);
#endif

    /* Close over dependencies: drop what lacks one.  Iterating to a fixed
     * point rather than assuming an order means the tables can be written in
     * whatever order reads best. */
    for (pass = 0; pass < MC_FEAT_LIMIT; pass++) {
        uint64_t before = avail;
        for (f = 0; f < MC_FEAT_LIMIT; f++) {
            uint64_t depends;

            if ((avail & MC_FEAT_BIT(f)) &&
                (feature(f, &depends) == nullptr || (depends & ~avail) != 0)) {
                avail &= ~MC_FEAT_BIT(f);
            }
        }

        if (avail == before) {
            break;
        }
    }

    return avail;
}

uint64_t mc__features_requested(uint64_t wanted) {
    uint64_t closed = wanted;
    uint64_t before;

    do {
        before = closed;
        for (unsigned f = 0; f < MC_FEAT_LIMIT; f++) {
            uint64_t depends;

            if ((closed & MC_FEAT_BIT(f)) && feature(f, &depends) != nullptr) {
                closed |= depends;
            }
        }
    } while (closed != before);

    return closed;
}

void mc__features_log(uint64_t active, uint64_t available) {
    unsigned f;
    if (!mc__debug()) {
        return;
    }

    for (f = 0; f < MC_FEAT_LIMIT; f++) {
        uint64_t depends;
        const char *name = feature(f, &depends);
        const char *state = (active & MC_FEAT_BIT(f))      ? "on"
                            : (available & MC_FEAT_BIT(f)) ? "available, not requested"
                                                           : "unavailable";

        if (name != nullptr) {
            MC_DEBUG_LOG("feature %-18s %s", name, state);
        }
    }
}
