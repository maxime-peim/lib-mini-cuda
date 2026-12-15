/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/kernels.c — which embedded kernels an architecture has.
 */

#include "experimental/kernels.h"

#include <stddef.h>
#include <stdint.h>

const mc_arch_kernels_t *mc__kernels_for(const mc_arch_desc_t *arch) {
    static const mc_arch_kernels_t none;
    /* As hal/registry.c: the architectures mc/CMakeLists.txt selected. */
    static const mc_arch_kernels_t *const all[] = {
#if MC_HAVE_ARCH_AMPERE
        &mc__kernels_ampere,
#endif
#if MC_HAVE_ARCH_AMPERE_GA10X
        &mc__kernels_ampere_ga10x,
#endif
#if MC_HAVE_ARCH_ADA
        &mc__kernels_ada,
#endif
#if MC_HAVE_ARCH_HOPPER
        &mc__kernels_hopper,
#endif
        &none,
    };

    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (arch != nullptr && all[i]->sm_version == arch->sm.version) {
            return all[i];
        }
    }

    return &none;
}
