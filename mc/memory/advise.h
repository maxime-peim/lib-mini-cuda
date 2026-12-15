/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/advise.h — the host pages of managed memory a range touches, and
 * what libmc records of them, shared by memory/advise.c (which implements it)
 * and stream/prefetch.c.
 */
#ifndef MC_MEMORY_ADVISE_H
#define MC_MEMORY_ADVISE_H

#include "context/context.h"
#include "memory/block.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <stddef.h>

/* The host pages of a managed block that a range touches. */
typedef struct {
    mc_block_t *block; /* nullptr: memory libmc does not know */
    NvU64 base;        /* page-aligned */
    NvU64 length;      /* whole pages */
} mc_managed_pages_t;

/* Resolve [ptr, ptr + n) to the pages it touches.  MC_EINVAL for n == 0,
 * memory libmc knows that is not managed, or a range past the end of its
 * allocation; memory libmc does not know resolves with no block, as libcuda
 * hands it to UVM. */
mc_status_t mc__managed_pages(mc_ctx_t *ctx, const void *ptr, size_t n, mc_managed_pages_t *out);

/* Record a prefetch to `location` on every page of `pg`, for the range
 * queries. */
void mc__managed_record_prefetch(const mc_managed_pages_t *pg, mc_mem_location_t location);

#endif /* MC_MEMORY_ADVISE_H */
