/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/block.c — the blocks behind mc_malloc_device and mc_malloc_host
 * (MC_VAS_UVM), and the windows they are carved from.
 *
 * libcuda backs every cuMemAlloc with 2 MiB RM blocks, maps each as one UVM
 * external range inside a reserved window of CPU address space, and registers
 * it with the GPU's third-party P2P object (gpu/init.c).  It backs every
 * cuMemAllocHost the same way, from the same windows: the window slot is backed
 * with shared anonymous pages, which RM pins as an OS descriptor and UVM maps at
 * the same address.  A write-combined cuMemHostAlloc block is RM's sysmem
 * instead, mapped over the slot through nvidiactl.
 *
 * This file keeps the same two tables: the windows, whose 2 MiB slots are the
 * bitmap placement works on, and the blocks placed in them.  A window is
 * released when its last block goes, except the first device window, which
 * stays for the life of the context.
 */

#include "memory/block.h"

#include "base/bits.h"
#include "base/log.h"
#include "base/page.h"
#include "base/table.h"
#include "context/context.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/device_table.h"
#include "gpu/gpu.h"
#include "gpu/host_share.h"
#include "gpu/init.h"
#include "gpu/vaspace.h"
#include "memory/alloc.h"

#include <nvtypes.h>

#include <stdckdint.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static NvU64 window_granule(const mc_ctx_t *ctx) {
    return ctx->uvm_pageable ? MC_WINDOW_GRANULE_PAGEABLE : MC_WINDOW_GRANULE;
}

static uint32_t window_slots(const mc_window_t *w) {
    return (uint32_t)(w->size / MC_BLOCK_BYTES);
}

/* The 2 MiB slots a block of `size` bytes occupies: a host block of whole
 * pages takes the slots it reaches into, as libcuda's does. */
static uint32_t block_slots(NvU64 size) {
    return (uint32_t)((size + MC_BLOCK_BYTES - 1) / MC_BLOCK_BYTES);
}

static uint32_t words_for(uint32_t bits) {
    return (bits + 63) / 64;
}

/* Claim a window entry: the first released one, else a new one at the end. */
static bool window_is_free(const void *record) {
    return ((const mc_window_t *)record)->base == 0;
}

static int window_claim(mc_ctx_t *ctx) {
    int i =
        mc__table_find_free(ctx->windows, ctx->window_len, sizeof(*ctx->windows), window_is_free);

    if (i >= 0) {
        return i;
    }

    if (ctx->window_len == ctx->window_cap) {
        mc_window_t *grown =
            mc__table_grow(ctx->windows, &ctx->window_cap, sizeof(*ctx->windows), 4);
        if (grown == nullptr) {
            return -1;
        }

        ctx->windows = grown;
    }

    return ctx->window_len++;
}

/* Whether the first device window is open. */
static bool have_first(const mc_ctx_t *ctx) {
    for (int i = 0; i < ctx->window_len; i++) {
        if (ctx->windows[i].first) {
            return true;
        }
    }

    return false;
}

/* measured: A2 615.71.09; varies with the board; gated by its name.
 * libcuda's first context puts its own buffers at the start of the first
 * device window, and allocations follow them.  libmc leaves that much of the
 * window empty, so its allocations fall where libcuda's do; it backs none of
 * it.  Measured on the boards below with UVM reaching pageable memory
 * (cards/init/cuCtxCreate.md, section 4, in libcuda-research); elsewhere
 * nothing is left, the layout being unmeasured. */
static const struct {
    const char *board;
    NvU64 bytes;
} context_regions[] = {{"NVIDIA A2", 0x7c00000ULL}};

static uint32_t context_slots(const mc_ctx_t *ctx) {
    if (!ctx->uvm_pageable || ctx->gpu == nullptr || ctx->gpu->info == nullptr) {
        return 0;
    }

    for (size_t i = 0; i < sizeof(context_regions) / sizeof(context_regions[0]); i++) {
        if (strcmp(ctx->gpu->info->name, context_regions[i].board) == 0) {
            return (uint32_t)(context_regions[i].bytes / MC_BLOCK_BYTES);
        }
    }

    return 0;
}

/* Reserve a window with room for `need` bytes (0 for none in particular) and
 * return its index, or -1.  It is the window's least size unless `need` is
 * larger: for the first device window, MC_WINDOW_FIRST* at its base; for
 * any other, the granule, placed by the kernel. */
static int window_open(mc_ctx_t *ctx, NvU64 need, bool managed) {
    bool first = !managed && !have_first(ctx);
    mc_window_t *w;
    uint64_t *slots;
    NvU64 least;
    NvU64 size;
    NvU64 base;
    int i;

    i = window_claim(ctx);
    if (i < 0) {
        return -1;
    }

    if (first) {
        least = ctx->uvm_pageable ? MC_WINDOW_FIRST_PAGEABLE : MC_WINDOW_FIRST;
    } else {
        least = window_granule(ctx);
    }

    size = need > least ? need : least;
    base = mc__va_window_reserve(size, first ? MC_WINDOW_FIRST_BASE : 0, window_granule(ctx));
    if (base == 0) {
        return -1;
    }

    slots = calloc(words_for((uint32_t)(size / MC_BLOCK_BYTES)), sizeof(*slots));
    if (slots == nullptr) {
        mc__va_window_release(base, size);
        return -1;
    }

    if (first) {
        mc__bits_set_run(slots, 0, context_slots(ctx));
    }

    w = &ctx->windows[i];
    w->base = base;
    w->size = size;
    w->slots = slots;
    w->blocks = 0;
    w->managed = managed;
    w->first = first;
    return i;
}

/* Give window `w` back to the address space and free its slot map. */
static void window_release(mc_window_t *w) {
    mc__va_window_release(w->base, w->size);
    free(w->slots);
    memset(w, 0, sizeof(*w));
}

/* Release window `i` when it holds no block.  The first device window is
 * kept. */
static void window_release_if_empty(mc_ctx_t *ctx, int i) {
    mc_window_t *w = &ctx->windows[i];

    if (w->first || w->base == 0 || w->blocks != 0) {
        return;
    }

    window_release(w);
}

/* Find room for `count` 2 MiB slots in an open window, first fit over the
 * windows in order, else open one.  Returns the window and the first slot of
 * the run, or -1. */
static int place(mc_ctx_t *ctx, uint32_t count, bool managed, uint32_t *out_slot) {
    int64_t s;
    int i;

    for (i = 0; i < ctx->window_len; i++) {
        mc_window_t *w = &ctx->windows[i];
        if (w->base == 0 || w->managed != managed) {
            continue;
        }

        s = mc__bits_find_run(w->slots, window_slots(w), count);
        if (s >= 0) {
            *out_slot = (uint32_t)s;
            return i;
        }
    }

    i = window_open(ctx, (NvU64)count * MC_BLOCK_BYTES, managed);
    if (i < 0) {
        return -1;
    }

    *out_slot = 0;
    return i;
}

static mc_window_t *first_window(mc_ctx_t *ctx) {
    for (int i = 0; i < ctx->window_len; i++) {
        if (ctx->windows[i].first && ctx->windows[i].base != 0) {
            return &ctx->windows[i];
        }
    }

    return nullptr;
}

NvU64 mc__block_window_take(mc_ctx_t *ctx, NvU64 size) {
    mc_window_t *w = first_window(ctx);
    uint32_t count = (uint32_t)(size / MC_BLOCK_BYTES);
    uint32_t at = 0;

    if (w == nullptr) {
        return 0;
    }

    for (uint32_t s = window_slots(w); s-- > 0;) {
        if (w->slots[s / 64] & (1ULL << (s % 64))) {
            at = s + 1;
            break;
        }
    }

    if ((uint64_t)at + count > window_slots(w)) {
        return 0;
    }

    mc__bits_set_run(w->slots, at, count);
    return w->base + (NvU64)at * MC_BLOCK_BYTES;
}

void mc__block_window_give(mc_ctx_t *ctx, NvU64 va, NvU64 size) {
    mc_window_t *w = first_window(ctx);

    if (w != nullptr && va >= w->base && va - w->base < w->size) {
        mc__bits_clear_run(w->slots, (uint32_t)((va - w->base) / MC_BLOCK_BYTES),
                           (uint32_t)(size / MC_BLOCK_BYTES));
    }
}

static bool block_is_free(const void *record) {
    return ((const mc_block_t *)record)->va == 0;
}

static int block_claim(mc_ctx_t *ctx) {
    int i = mc__table_find_free(ctx->blocks, ctx->block_len, sizeof(*ctx->blocks), block_is_free);

    if (i >= 0) {
        return i;
    }

    if (ctx->block_len == ctx->block_cap) {
        mc_block_t *grown = mc__table_grow(ctx->blocks, &ctx->block_cap, sizeof(*ctx->blocks), 64);
        if (grown == nullptr) {
            return -1;
        }

        ctx->blocks = grown;
    }

    return ctx->block_len++;
}

/* Pinned host memory, which every GPU with a context maps (mc__host_share). */
static bool is_host(mc_block_kind_t kind) {
    return kind == MC_BLOCK_HOST || kind == MC_BLOCK_HOST_WC;
}

/* The RM memory behind a block of `kind` at `va`, and its CPU mapping for
 * the host kinds.  On failure nothing is held and the slots are PROT_NONE. */
static NV_STATUS block_memory(mc_ctx_t *ctx, mc_block_kind_t kind, NvU64 va, NvU64 size,
                              NvHandle *out_mem, NvP64 *out_rm_map) {
    NV_STATUS st = NV_ERR_INVALID_ARGUMENT;

    switch (kind) {
    case MC_BLOCK_DEVICE:
        return mc__rm_alloc_device_block(ctx->ctl_fd, ctx->h_client, ctx->h_device, size, false,
                                         out_mem);
    case MC_BLOCK_HOST:
        if (!mc__va_window_back(va, size, -1)) {
            return NV_ERR_NO_MEMORY;
        }

        st = mc__rm_alloc_os_descriptor_at(ctx->dev_fd, ctx->h_client, ctx->h_device, va, size,
                                           out_mem);
        break;
    case MC_BLOCK_HOST_WC:
        st = mc__rm_alloc_sysmem_block_at(ctx->ctl_fd, ctx->h_client, ctx->h_device, va, size, true,
                                          out_mem, out_rm_map);
        break;
    case MC_BLOCK_MANAGED:
        /* No RM object: UVM backs the range on first touch. */
        if (!mc__va_window_back(va, size, ctx->uvm_fd)) {
            return NV_ERR_NO_MEMORY;
        }

        st = mc__uvm_validate_va_range(ctx->uvm_fd, va, size);
        if (st == NV_OK) {
            st = mc__uvm_disable_read_duplication(ctx->uvm_fd, va, size);
        }

        break;
    }

    if (st != NV_OK) {
        mc__va_window_unback(va, size);
    }

    return st;
}

/* Release the RM memory of a block of `kind` at `va`, after its UVM range, in
 * libcuda's order: a cached host block's slots go back to PROT_NONE after the
 * RM object, a write-combined one's between its unmap and its free. */
static void block_memory_release(mc_ctx_t *ctx, mc_block_kind_t kind, NvU64 va, NvU64 size,
                                 NvHandle h_mem, NvP64 rm_map) {
    if (kind == MC_BLOCK_MANAGED) {
        mc__va_window_unback(va, size); /* which also ends the UVM range */
        return;
    }

    if (kind == MC_BLOCK_HOST_WC) {
        mc__rm_unmap_memory(ctx->ctl_fd, ctx->h_client, ctx->h_device, h_mem, rm_map);
        mc__va_window_unback(va, size);
    }

    mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, h_mem, "d_user_mem");
    if (kind == MC_BLOCK_HOST) {
        mc__va_window_unback(va, size);
    }
}

/* Open a block of `size` bytes: a window slot run, the RM memory, its UVM
 * mapping and, for vidmem, its registration.  Returns the block index, or -1
 * with nothing held. */
static int block_open(mc_ctx_t *ctx, NvU64 size, mc_block_kind_t kind) {
    mc_block_t *b;
    NvHandle h_mem = 0;
    NvP64 rm_map = 0;
    NvU64 va;
    uint32_t slot = 0;
    bool registered = false;
    NV_STATUS st;
    int wi;
    int bi;

    wi = place(ctx, block_slots(size), kind == MC_BLOCK_MANAGED, &slot);
    if (wi < 0) {
        MC_ERROR_LOG("mc__block_alloc: no window for %#llx bytes", (unsigned long long)size);
        return -1;
    }

    va = ctx->windows[wi].base + (NvU64)slot * MC_BLOCK_BYTES;
    bi = block_claim(ctx);
    if (bi < 0) {
        goto fail;
    }

    st = block_memory(ctx, kind, va, size, &h_mem, &rm_map);
    if (st != NV_OK) {
        goto fail;
    }

    /* libcuda registers before it maps (cards/memory/cuMemAlloc.md, probe
     * memory/mem_alloc in libcuda-research).  A refusal leaves the block usable,
     * so it is not an error here. */
    if (kind == MC_BLOCK_DEVICE && ctx->h_p2p != 0) {
        registered = mc__rm_register_vidmem(ctx->ctl_fd, ctx->h_client, ctx->h_p2p, h_mem, va,
                                            size) == NV_OK;
    }

    if (kind != MC_BLOCK_MANAGED &&
        mc__uvm_map_buffer_range_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                    h_mem, va, size, 0, "d_user") != NV_OK) {
        if (registered) {
            mc__rm_unregister_vidmem(ctx->ctl_fd, ctx->h_client, ctx->h_p2p, h_mem);
        }

        block_memory_release(ctx, kind, va, size, h_mem, rm_map);
        goto fail;
    }

    if (is_host(kind) && mc__host_share(ctx->gpu, h_mem, va, size, 0) != NV_OK) {
        mc__uvm_free_range(ctx->uvm_fd, va, "d_user");
        block_memory_release(ctx, kind, va, size, h_mem, rm_map);
        goto fail;
    }

    b = mc__block_at(ctx, bi);
    b->hints = nullptr;
    if (kind == MC_BLOCK_MANAGED) {
        b->hints = calloc(size / mc__page_bytes(), sizeof(*b->hints));
        if (b->hints == nullptr) {
            block_memory_release(ctx, kind, va, size, h_mem, rm_map);
            goto fail;
        }
    }

    b->va = va;
    b->size = size;
    b->h_mem = h_mem;
    b->kind = kind;
    b->rm_map = rm_map;
    b->window = wi;
    b->slot = slot;
    b->registered = registered;
    b->pieces = 0;
    b->id = mc__next_id();
    mc__bits_set_run(ctx->windows[wi].slots, slot, block_slots(size));
    ctx->windows[wi].blocks++;
    return bi;

fail:
    window_release_if_empty(ctx, wi);
    return -1;
}

/* Find a 2 MiB block of the kind wanted with `count` free units, first fit
 * over the blocks. */
/* A 2 MiB block is carved into pieces; a larger one is a single allocation. */
static bool holds_pieces(const mc_block_t *b) {
    return b->size == MC_BLOCK_BYTES;
}

static int piece_place(mc_ctx_t *ctx, mc_block_kind_t kind, uint32_t count, uint32_t *out_unit) {
    int64_t unit;
    int i;

    for (i = 0; i < ctx->block_len; i++) {
        mc_block_t *b = mc__block_at(ctx, i);
        if (b->va == 0 || b->kind != kind || !holds_pieces(b)) {
            continue;
        }

        unit = mc__bits_find_run(b->units, (uint32_t)MC_BLOCK_UNITS, count);
        if (unit >= 0) {
            *out_unit = (uint32_t)unit;
            return i;
        }
    }

    return -1;
}

void mc__block_init(mc_ctx_t *ctx) {
    if (ctx->window_len == 0 && window_open(ctx, 0, false) < 0) {
        MC_WARN_LOG("mc__block_init: no device window yet; the first allocation retries");
    }
}

/* The units a piece of `n` bytes (at most a block) occupies. */
static uint32_t piece_units(NvU64 n) {
    return (uint32_t)((n + MC_BLOCK_PIECE_BYTES - 1) / MC_BLOCK_PIECE_BYTES);
}

NvU64 mc__block_alloc(mc_ctx_t *ctx, NvU64 n, mc_block_kind_t kind, int *out_block) {
    mc_block_t *b;
    uint32_t count;
    uint32_t unit = 0;
    NvU64 grain = kind == MC_BLOCK_DEVICE ? MC_BLOCK_BYTES : mc__page_bytes();
    NvU64 size;
    int bi;

    if (n == 0) {
        return 0;
    }

    if (n <= MC_BLOCK_BYTES) {
        count = piece_units(n);
        bi = piece_place(ctx, kind, count, &unit);
        if (bi < 0) {
            bi = block_open(ctx, MC_BLOCK_BYTES, kind);
            unit = 0;
        }

        if (bi < 0) {
            return 0;
        }

        b = mc__block_at(ctx, bi);
        mc__bits_set_run(b->units, unit, count);
        b->pieces++;
        *out_block = bi;
        return b->va + (NvU64)unit * MC_BLOCK_PIECE_BYTES;
    }

    if (ckd_add(&size, n, grain - 1)) {
        return 0;
    }

    size = mc__align_down(size, grain);
    if (size > MC_BLOCK_MAX_BYTES) {
        return 0;
    }

    bi = block_open(ctx, size, kind);
    if (bi < 0) {
        return 0;
    }

    b = mc__block_at(ctx, bi);
    b->pieces = 1;
    *out_block = bi;
    return b->va;
}

/* Release block `bi`: its UVM range, RM memory and window slots, in
 * libcuda's order. */
static void block_release(mc_ctx_t *ctx, int bi) {
    mc_block_t *b = mc__block_at(ctx, bi);
    mc_window_t *w = &ctx->windows[b->window];

    if (b->registered) {
        mc__rm_unregister_vidmem(ctx->ctl_fd, ctx->h_client, ctx->h_p2p, b->h_mem);
    }

    if (is_host(b->kind)) {
        mc__host_unshare(b->va);
    }

    if (b->kind != MC_BLOCK_MANAGED) {
        mc__uvm_free_range(ctx->uvm_fd, b->va, "d_user");
    }

    block_memory_release(ctx, b->kind, b->va, b->size, b->h_mem, b->rm_map);

    mc__bits_clear_run(w->slots, b->slot, block_slots(b->size));
    w->blocks--;
    window_release_if_empty(ctx, b->window);
    free(b->hints);
    memset(b, 0, sizeof(*b));
}

static void managed_reset_log(NvU64 base, NvU64 length, const char *call, NV_STATUS st) {
    if (st != NV_OK) {
        MC_WARN_LOG("managed reset(0x%" NvU64_fmtx "+0x%" NvU64_fmtx "): %s status=0x%x", base,
                    length, call, st);
    }
}

/* What cuMemFree does to a managed piece's pages before releasing it: drop every
 * advice in libcuda's order, accessed-by for each visible GPU in ordinal order
 * and then the CPU, as libcuda clears every processor it registered
 * (mem_managed_block).  A failed call is logged and the rest still run: the
 * memory goes either way. */
static void managed_reset(mc_ctx_t *ctx, NvU64 base, NvU64 length) {
    int gpus = 0;
    mc_gpu_t gpu;

    managed_reset_log(base, length, "disable read duplication",
                      mc__uvm_disable_read_duplication(ctx->uvm_fd, base, length));
    if (mc__gpu_count(&gpus) != MC_OK) {
        gpus = 0;
    }

    for (int k = 0; k < gpus; k++) {
        if (mc__gpu_lookup(k, &gpu) == MC_OK) {
            managed_reset_log(base, length, "unset accessed-by (GPU)",
                              mc__uvm_unset_accessed_by(ctx->uvm_fd, base, length, gpu.inst_uuid));
        }
    }

    managed_reset_log(
        base, length, "unset accessed-by (CPU)",
        mc__uvm_unset_accessed_by(ctx->uvm_fd, base, length, NV_PROCESSOR_UUID_CPU_DEFAULT.uuid));
    managed_reset_log(base, length, "unset preferred location",
                      mc__uvm_unset_preferred_location(ctx->uvm_fd, base, length));
}

void mc__block_free(mc_ctx_t *ctx, int bi, NvU64 va, NvU64 n) {
    mc_block_t *b = mc__block_at(ctx, bi);

    /* libcuda drops a managed piece's advice over the pages it touches,
     * whether or not its block goes with it. */
    if (b->kind == MC_BLOCK_MANAGED) {
        NvU64 page = mc__page_bytes();
        NvU64 lo = mc__align_down(va, page);
        NvU64 hi = mc__align_up(va + n, page);

        managed_reset(ctx, lo, hi - lo);
        /* A larger block goes with its one piece below, hints and all: zeroing
         * them first would touch every page of a large reservation's array. */
        if (holds_pieces(b)) {
            memset(b->hints + (lo - b->va) / page, 0, (hi - lo) / page * sizeof(*b->hints));
        }
    }

    if (holds_pieces(b)) {
        mc__bits_clear_run(b->units, (uint32_t)((va - b->va) / MC_BLOCK_PIECE_BYTES),
                           piece_units(n));
        b->pieces--;
        if (b->pieces > 0) {
            return;
        }
    }

    block_release(ctx, bi);
}

void mc__block_fini(mc_ctx_t *ctx) {
    int i;

    for (i = 0; i < ctx->block_len; i++) {
        if (ctx->blocks[i].va != 0) {
            block_release(ctx, i);
        }
    }

    for (i = 0; i < ctx->window_len; i++) {
        if (ctx->windows[i].base != 0) {
            window_release(&ctx->windows[i]);
        }
    }

    free(ctx->windows);
    free(ctx->blocks);
    ctx->windows = nullptr;
    ctx->blocks = nullptr;
    ctx->window_len = ctx->window_cap = ctx->block_len = ctx->block_cap = 0;
}
