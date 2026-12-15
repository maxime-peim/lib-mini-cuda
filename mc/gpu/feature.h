/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/feature.h — feature availability, implemented by gpu/feature.c.
 */
#ifndef MC_GPU_FEATURE_H
#define MC_GPU_FEATURE_H

#include "hal/arch.h"

#include <mc/mc.h>

#include <stdint.h>

/* Features this architecture and this build can provide, with dependencies
 * closed transitively.  Independent of what a caller requested. */
uint64_t mc__features_available(const mc_arch_desc_t *arch);

/* The research features this architecture can provide, before dependencies
 * are closed.  Defined by experimental/features.c in a build with the research
 * paths; mc__features_available asks only there. */
uint64_t mc__features_research(const mc_arch_desc_t *arch);

/* `wanted` with every feature it depends on added, transitively: what
 * mc_init_ex brings up for a request (mc_init_params_t.features). */
uint64_t mc__features_requested(uint64_t wanted);

/* Research feature f's name (mc_experimental.h numbers them from 32), with
 * what it depends on in *depends; nullptr for an id with no research feature.
 * Defined by experimental/features.c, asked only in a build with the research
 * paths. */
const char *mc__feature_research(unsigned f, uint64_t *depends);

/* Log every feature's state under MC_VERBOSE. */
void mc__features_log(uint64_t active, uint64_t available);

#endif /* MC_GPU_FEATURE_H */
