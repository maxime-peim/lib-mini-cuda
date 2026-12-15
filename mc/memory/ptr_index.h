/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/ptr_index.h — the process's index of allocations, by
 * address.  Every context's allocations share one address space, so a pointer
 * names one allocation process-wide; libcuda finds it from any context, or
 * none, at a cost that does not grow with the allocation count
 * (probes/memory/mem_pointer_xctx in libcuda-research).  Lookups take no lock:
 * a radix tree after jemalloc's rtree (memory/ptr_index.c).
 */
#ifndef MC_MEMORY_PTR_INDEX_H
#define MC_MEMORY_PTR_INDEX_H

#include "memory/alloc.h"

#include <nvtypes.h>

#include <stdint.h>

/* What a pointer query needs of an allocation, so another context, or none,
 * can answer without reading the owner's table: the slot as published and its
 * block's facts.  Built by mc__pointer_snapshot (pointer.c). */
typedef struct {
    mc_alloc_t alloc;
    int ordinal; /* the owner's device */
    NvU64 block_id;
    NvU64 block_va;
    NvU64 block_size;
    bool block_registered;
    uint32_t va_space_token;
} mc_ptr_snapshot_t;

/* What a lookup learns of an allocation, copied out of the index. */
typedef struct {
    NvU64 base;
    NvU64 size;
    NvU64 gpu_va;
    const mc_ctx_t *ctx; /* the owner */
    int slot;            /* its index in the owner's allocation table */
    mc_ptr_snapshot_t snap;
} mc_ptr_entry_t;

/* Index `slot`, just filled in `ctx`'s table.  When the index cannot grow the allocation stays its
 * context's alone, and a warning says so. */
void mc__ptr_index_add(mc_ctx_t *ctx, const mc_alloc_t *slot);

/* Take `slot`'s snapshot again, after its owner changed it. */
void mc__ptr_index_update(mc_ctx_t *ctx, const mc_alloc_t *slot);

/* Forget the allocation that starts at `base`, if indexed. */
void mc__ptr_index_remove(const void *base);

/* Forget every allocation of `ctx`, before its table goes. */
void mc__ptr_index_drop(const mc_ctx_t *ctx);

/* The allocation containing `ptr`, anywhere inside it, and ptr's offset in it.
 * False when no indexed allocation contains it.  Safe from any thread at any
 * time; a pointer freed while it is looked up may be found or not. */
bool mc__ptr_index_find(const void *ptr, mc_ptr_entry_t *out, NvU64 *out_offset);

/* The context that owns the allocation containing `ptr`, or NULL: what a call made with no
 * context frees or changes it through, as libcuda's do (memory/mem_states, no_ctx). */
mc_ctx_t *mc__ptr_index_owner(const void *ptr);

#endif /* MC_MEMORY_PTR_INDEX_H */
