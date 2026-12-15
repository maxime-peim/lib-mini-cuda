/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/carrier.h — the research paths' carrier allocations
 * (mc_carrier_malloc_*, mc_experimental.h), implemented by
 * experimental/carrier.c.
 */
#ifndef MC_EXPERIMENTAL_CARRIER_H
#define MC_EXPERIMENTAL_CARRIER_H

#include "experimental/ext.h"

#include <mc/mc_experimental.h>

#include <nvtypes.h>

#include <stddef.h>

/* Check a carrier copy as mc_carrier_memcpy does and translate it: the
 * carrier both pointers fall in and each side's GPU VA.  MC_OK, or
 * MC_EINVAL with the outputs untouched. */
mc_status_t mc__carrier_resolve(mc_ctx_t *ctx, const void *dst, const void *src, size_t n,
                                mc_vas_t *vas, NvU64 *dst_gpu_va, NvU64 *src_gpu_va);

/* Release every carrier allocation the caller left, at context teardown
 * (mc_ctx_ext_t.allocs_down): the carrier VA spaces are gone already. */
void mc__carrier_reap(mc_ctx_t *ctx);

#endif /* MC_EXPERIMENTAL_CARRIER_H */
