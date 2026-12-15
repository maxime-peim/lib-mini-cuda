/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/features.h — the research features an architecture can
 * provide, implemented by experimental/features.c.
 */
#ifndef MC_EXPERIMENTAL_FEATURES_H
#define MC_EXPERIMENTAL_FEATURES_H

#include "hal/arch.h"

#include <stdint.h>

/* The research features `arch` can provide, before dependencies are closed,
 * as gpu/feature.h declares it for gpu/feature.c, which may not include this
 * header. */
uint64_t mc__features_research(const mc_arch_desc_t *arch);

/* Research feature f's name and dependencies, as gpu/feature.h declares it. */
const char *mc__feature_research(unsigned f, uint64_t *depends);

#endif /* MC_EXPERIMENTAL_FEATURES_H */
