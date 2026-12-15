/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/pointer.h — what memory/pointer.c lends the pointer index.
 */
#ifndef MC_MEMORY_POINTER_H
#define MC_MEMORY_POINTER_H

#include "memory/alloc.h"
#include "memory/ptr_index.h"

/* `slot`'s snapshot in `ctx`, its owner: what a pointer query from another
 * context, or none, answers from. */
void mc__pointer_snapshot(mc_ctx_t *ctx, const mc_alloc_t *slot, mc_ptr_snapshot_t *out);

#endif /* MC_MEMORY_POINTER_H */
