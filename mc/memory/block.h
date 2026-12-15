/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/block.h — the blocks behind mc_malloc_device and mc_malloc_host
 * (MC_VAS_UVM), implemented by memory/block.c.
 *
 * A block is one RM allocation, mapped as one UVM external range at a GPU VA
 * inside a window of reserved CPU address space.  Blocks are what libcuda
 * allocates every cuMemAlloc and cuMemAllocHost from: device blocks of whole
 * 2 MiB pages of vidmem, host blocks of pinned pages backing the window itself,
 * so their CPU VA is their GPU VA, cached or write-combined.
 */
#ifndef MC_MEMORY_BLOCK_H
#define MC_MEMORY_BLOCK_H

#include "context/context.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <stdint.h>

/* Windows and the VA pool.  Windows are reserved outside the VA pool (vaspace.c)
 * and are the only address space block memory is mapped in: a block is mapped
 * at its window address, so its CPU VA is its GPU VA, as the invariant the
 * unified-memory mapping needs.  The first device window is placed at
 * MC_WINDOW_FIRST_BASE, where libcuda's is (cards/memory/cuMemAlloc.md, probe
 * memory/mem_alloc in libcuda-research); later windows take the address the
 * kernel gives them.  The VA pool holds the channel resources, the prefetch
 * semaphores and the free markers (mempool_marks.c), never blocks. */

/* A window of reserved CPU address space that blocks are carved from.  GPU
 * VA == CPU VA, as for every UVM mapping.  base == 0 marks a released window;
 * the first device window is never released.  Managed blocks take windows of
 * their own, kernel-placed as libcuda's are. */
struct mc_window {
    NvU64 base;
    NvU64 size;      /* a multiple of MC_BLOCK_BYTES */
    uint64_t *slots; /* one bit per 2 MiB slot: set while a block occupies it */
    int blocks;      /* live blocks in this window */
    bool managed;    /* holds managed blocks only, and only those go here */
    bool first;      /* the first device window, kept for the context's life */
};

/* Blocks (block.c): a request of up to 2 MiB is carved from a 2 MiB block of
 * its kind in 512-byte units, as libcuda does (cards/memory/cuMemAlloc.md and
 * cuMemAllocHost.md in libcuda-research), and a larger request gets a block of
 * its own: whole 2 MiB pages of vidmem, or whole host pages occupying whole
 * 2 MiB window slots. */
#define MC_BLOCK_BYTES (2ULL * 1024ULL * 1024ULL)
#define MC_BLOCK_PIECE_BYTES 512ULL
#define MC_BLOCK_UNITS (MC_BLOCK_BYTES / MC_BLOCK_PIECE_BYTES)
/* The largest block: its slot count, rounded up to whole 64-bit words, must fit
 * the 32-bit counts the window and block tables keep.  No mapping gets near
 * it, so nothing real is refused. */
#define MC_BLOCK_MAX_BYTES ((0xFFFFFFFFULL & ~63ULL) * MC_BLOCK_BYTES)

/* What a block holds.  Pieces are carved only from a block of their kind. */
typedef enum {
    MC_BLOCK_DEVICE,  /* vidmem, registered with the P2P object */
    MC_BLOCK_HOST,    /* the window's own pages, pinned as an OS descriptor */
    MC_BLOCK_HOST_WC, /* write-combined sysmem, mapped through nvidiactl */
    MC_BLOCK_MANAGED, /* a UVM managed range, mapped from the UVM fd */
} mc_block_kind_t;

/* What libcuda records of each host page of managed memory, and answers range
 * queries from (memory/advise.c): the advice bits, and the location of the last
 * prefetch as it was given (type 0: none). */
typedef struct {
    uint8_t advice;
    uint8_t prefetch_type; /* mc_mem_location_type_t */
    int32_t prefetch_id;
} mc_page_hint_t;

/* A block: one RM allocation mapped at `va`.  va == 0 marks a free entry.  A
 * 2 MiB block is carved into pieces, one per live allocation, tracked by
 * `units`: one bit per 512-byte unit, set while a piece holds it.  A larger
 * block is one allocation, and `units` is unused. */
struct mc_block {
    NvU64 va;
    NvU64 size;
    NvHandle h_mem;
    mc_block_kind_t kind;
    NvP64 rm_map;    /* MC_BLOCK_HOST_WC: RM's key for its CPU mapping */
    int window;      /* index into ctx->windows */
    NvU32 slot;      /* first 2 MiB slot of the block inside its window */
    bool registered; /* registered with ctx->h_p2p */
    int pieces;      /* live allocations in this block */
    uint64_t id;     /* MC_POINTER_ATTR_MEMORY_BLOCK_ID, from mc__next_id */
    /* MC_BLOCK_MANAGED: one per host page. */
    mc_page_hint_t *hints;
    uint64_t units[MC_BLOCK_UNITS / 64];
};

/* The block at index `i` of the context's table.  A free entry has va 0. */
static inline mc_block_t *mc__block_at(mc_ctx_t *ctx, int i) {
    return &ctx->blocks[i];
}

/* The first window is placed here, as libcuda's is, so device addresses fall in
 * the same range.  Any window the kernel places elsewhere still works. */
#define MC_WINDOW_FIRST_BASE 0x10000000000ULL

/* Window sizes, as libcuda chooses them by whether UVM gives the GPUs access
 * to pageable memory (ctx->uvm_pageable; cards/memory/cuMemAlloc.md in
 * libcuda-research).  The first window, at 1 TiB, is FIRST bytes.  Every
 * later one is kernel-placed, aligned to GRANULE, and GRANULE bytes unless a
 * request needs more. */
#define MC_WINDOW_FIRST_PAGEABLE (512ULL << 20)
#define MC_WINDOW_GRANULE_PAGEABLE (512ULL << 20)
#define MC_WINDOW_FIRST (64ULL << 20)
#define MC_WINDOW_GRANULE (32ULL << 20)

/* Reserve the first window at context creation, as libcuda does, so the first
 * allocation makes no address-space change.  A failure is not fatal: the next
 * allocation tries again. */
void mc__block_init(mc_ctx_t *ctx);

/* A pool range in the first device window, which libcuda uses as its oldest
 * pool reservation: after the window's last occupied slot, if `size` (a
 * multiple of MC_BLOCK_BYTES) fits there.  Returns its address, or 0 when
 * there is no first window or no room. */
NvU64 mc__block_window_take(mc_ctx_t *ctx, NvU64 size);

/* Give back a range mc__block_window_take placed. */
void mc__block_window_give(mc_ctx_t *ctx, NvU64 va, NvU64 size);

/* Place an allocation of `n` bytes in a block of `kind` and return its GPU VA,
 * which is also its CPU VA, or 0 on failure.  A request of up to a
 * block is a piece of the first block of its kind with room for it, rounded up
 * to MC_BLOCK_PIECE_BYTES, else of a new block; a larger one gets a block of its
 * own, rounded up to whole blocks for vidmem and to whole pages for host
 * memory.  The block index is stored in *out_block for mc__block_free. */
NvU64 mc__block_alloc(mc_ctx_t *ctx, NvU64 n, mc_block_kind_t kind, int *out_block);

/* Release the piece of `n` bytes (as requested) at `va` in block `block`.  The block is
 * released with its last piece: unregister, free the UVM range and the RM
 * memory, and release its window when that was the window's last block. */
void mc__block_free(mc_ctx_t *ctx, int block, NvU64 va, NvU64 n);

/* Release every live block and every window.  Used by mc_fini after the
 * channels are down. */
void mc__block_fini(mc_ctx_t *ctx);

#endif /* MC_MEMORY_BLOCK_H */
