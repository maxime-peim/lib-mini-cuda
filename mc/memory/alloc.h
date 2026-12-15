/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/alloc.h — the allocation table, implemented by memory/alloc.c.
 *
 * The table is what lets mc_free take the opaque pointer a user holds and
 * recover the RM handle, GPU VA, size and kind recorded when the
 * buffer was created.
 */
#ifndef MC_MEMORY_ALLOC_H
#define MC_MEMORY_ALLOC_H

#include <mc/mc.h>

#include <nvtypes.h>

#include <stdint.h>

#define MC_UVM_EXTERNAL_SEGMENTS_MAX 3

/* What an allocation-table slot holds, which decides how it is released
 * (mc__alloc_release). */
typedef enum {
    MC_ALLOC_NONE = 0,        /* a free slot */
    MC_ALLOC_DEVICE_BLOCK,    /* mc_malloc_device: a piece of a device block */
    MC_ALLOC_HOST_BLOCK,      /* mc_malloc_host: a piece of a host block */
    MC_ALLOC_MANAGED,         /* mc_malloc_managed: a piece of a managed block */
    MC_ALLOC_HOST_REGISTERED, /* mc_host_register: caller-owned memory */
    MC_ALLOC_MEMPOOL,         /* mc_malloc_async: a piece of a mempool, `mempool` */
} mc_alloc_kind_t;

/* Allocation-table entry.  One slot per live buffer returned by
 * mc_malloc_device or mc_malloc_host; cleared on mc_free. */
typedef struct mc_alloc {
    /* user-visible pointer (CPU VA for host, GPU VA for device).
     * nullptr = slot free; this is also the canonical key
     * mc__alloc_table_lookup matches on. */
    void *ptr;
    NvHandle h_mem; /* RM memory handle */
    /* GPU VA (== (NvU64)ptr, Paper F1). */
    NvU64 gpu_va;
    /* The bytes copies may address. */
    NvU64 size;
    NvU64 requested; /* the size the caller asked for */
    mc_alloc_kind_t kind;
    /* A piece of a block: the block (block.c) that holds this allocation. */
    int block;
    /* A piece of a mempool: the mempool (memory/pool/mempool.c). */
    struct mc_mem_pool *mempool;
    /* page-aligned VA range described to RM/UVM for
     * mc_host_register; 0 for regular mc_malloc_* slots. */
    NvU64 map_base;
    NvU64 map_size;
    /* MC_POINTER_ATTR_SYNC_MEMOPS: 0 until mc_pointer_set_attribute or a
     * P2P tokens query sets it (memory/pointer.c). */
    bool sync_memops;
    /* MC_POINTER_ATTR_BUFFER_ID, from mc__next_id.  MEMORY_BLOCK_ID is the
     * slot's own id for memory that is its own block (a registration); a block piece reads its
     * block's id and a pool piece its chunk's, and pointer.c takes it from there. */
    uint64_t buffer_id;
    uint64_t block_id;
    int uvm_segment_count;
    NvU64 uvm_segment_base[MC_UVM_EXTERNAL_SEGMENTS_MAX];
    /* The UVM alias of a block piece for stream memory operations (mc__alloc_alias):
     * a VA-pool range below 2^40, 0 until first use.  libcuda pairs each cell
     * this way, a second cell of the same block getting its own. */
    NvU64 alias;
} mc_alloc_t;

/* The GPU-only alias VA of `slot`'s block, mapped on first use: a second UVM
 * external range of the block's RM memory at a VA-pool address, below 2^40 so a
 * semaphore's address field reaches it.  0 when the pool or UVM refuses.  Freed
 * with the slot (mc__alloc_release). */
NvU64 mc__alloc_alias(mc_ctx_t *ctx, mc_alloc_t *slot);

/* Release what `slot` holds, by its kind, and clear it.  `vas_live` is false
 * only in mc_fini, after the VA spaces are freed: blocks are released with
 * their windows by mc__block_fini, and the pool's memory with the pool.
 * Queued work must be finished. */
void mc__alloc_release(mc_ctx_t *ctx, mc_alloc_t *slot, bool vas_live);

/* Look up an mc_alloc_t slot by user pointer.  Returns nullptr if `ptr`
 * was not returned by mc_malloc_* on this context (or `ptr` is nullptr).
 * Cross-file callers (e.g. the chain-doorbell functions in
 * experimental/) use this to validate user-supplied pointer pairs
 * before dispatching a submission. */
mc_alloc_t *mc__alloc_table_lookup(mc_ctx_t *ctx, const void *ptr);

/* Look up the allocation containing `ptr`, which may point anywhere inside
 * it, as CUDA allows for copies.  *out_offset is ptr's offset from the
 * start.  Freeing still takes the exact pointer (mc__alloc_table_lookup). */
mc_alloc_t *mc__alloc_table_find(mc_ctx_t *ctx, const void *ptr, NvU64 *out_offset);

/* Claim a free allocation-table slot, growing the table if none is free.
 * Returns nullptr when the table cannot grow.  The pointer is valid until the
 * next insert on this context, so fill the slot before any other insert. */
mc_alloc_t *mc__alloc_table_insert(mc_ctx_t *ctx);

/* A process-wide id, never 0 and never repeated, as libcuda numbers buffers
 * and memory blocks for cuPointerGetAttribute.  The slot from
 * mc__alloc_table_insert has its buffer id already. */
uint64_t mc__next_id(void);

/* Release the UVM external ranges recorded for a registered-host slot.
 * mc_host_register may split one user range into several segments, so
 * teardown walks slot->uvm_segment_base[0 .. uvm_segment_count).  Used by
 * mc_host_unregister and by mc_fini's sweep over any slots the caller
 * never released. */
void mc__free_registered_uvm_ranges(mc_ctx_t *ctx, const mc_alloc_t *slot);

#endif /* MC_MEMORY_ALLOC_H */
