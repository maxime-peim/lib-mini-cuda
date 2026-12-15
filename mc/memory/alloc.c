/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/alloc.c — the allocation table and the public allocator surface.
 *
 * Owns mc_malloc_device, mc_malloc_pitch, mc_malloc_host, mc_malloc_host_wc,
 * mc_malloc_managed, mc_host_register, mc_host_get_flags, mc_gpu_va and
 * mc_mem_get_address_range, and the allocation table that lets mc_free
 * (context/free.c) recover an allocation's RM handle, GPU VA and size from the
 * opaque pointer the user holds.  The table is a growable array in the
 * context; its pointers are found through the process's index (ptr_index.c).
 *
 * Where the memory lives.  Device and host memory, and managed memory, are
 * carved from device windows (block.c) and mapped at their window address, so a
 * host block's CPU VA is its GPU VA: the Paper-F1 invariant CLAUDE.md states.
 * The VA pool is not used for them.  Pool pieces are in mempool.c, and
 * registrations keep the caller's memory.  The research paths' carrier
 * allocations are theirs (experimental/carrier.c).
 */

#include "memory/alloc.h"

#include "base/log.h"
#include "base/page.h"
#include "base/table.h"
#include "context/context.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/host_share.h"
#include "gpu/vaspace.h"
#include "memory/block.h"
#include "memory/pool/mempool.h"
#include "memory/ptr_index.h"

#include <nvtypes.h>

#include <errno.h>
#include <stdatomic.h>
#include <stdckdint.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* ── Allocation table helpers ──────────────────────────────────────────────
 *
 * The allocation table is a growable array in mc_ctx_t that tracks every
 * user buffer returned by mc_malloc_{device,host}.  It exists so mc_free can
 * take the opaque pointer the user got back and recover the associated RM
 * handle, GPU VA, size, and is_device bit.
 *
 * A linear scan is fast enough at the table sizes a process reaches, and
 * sidesteps allocator-inside-allocator concerns (a hash table would need its
 * own memory management that could interact badly with the library's VA pool
 * invariants).  A free slot is one with ptr == nullptr; mc_free clears the
 * whole struct on release.  The array only grows, so a slot's address changes
 * when a later insert reallocates it.
 */

uint64_t mc__next_id(void) {
    static atomic_uint_fast64_t next = 1;

    return atomic_fetch_add_explicit(&next, 1, memory_order_relaxed);
}

/* A new slot's buffer id.  The block id is set by whoever fills the slot, when
 * the memory is the slot's own block (alloc_commit's callers). */
static mc_alloc_t *with_buffer_id(mc_alloc_t *slot) {
    slot->buffer_id = mc__next_id();
    return slot;
}

static bool slot_is_free(const void *record) {
    return ((const mc_alloc_t *)record)->ptr == nullptr;
}

mc_alloc_t *mc__alloc_table_insert(mc_ctx_t *ctx) {
    int i = mc__table_find_free(ctx->allocs, ctx->alloc_len, sizeof(*ctx->allocs), slot_is_free);

    if (i >= 0) {
        return with_buffer_id(&ctx->allocs[i]);
    }

    if (ctx->alloc_len == ctx->alloc_cap) {
        mc_alloc_t *grown = mc__table_grow(ctx->allocs, &ctx->alloc_cap, sizeof(*ctx->allocs), 64);
        if (grown == nullptr) {
            return nullptr;
        }

        ctx->allocs = grown;
    }

    return with_buffer_id(&ctx->allocs[ctx->alloc_len++]);
}

/* A pointer's slot from the process's index, without a scan: *out_known is
 * false when the index does not hold it (one the index had no room for), and
 * the table must be searched. */
static mc_alloc_t *indexed(mc_ctx_t *ctx, const void *ptr, NvU64 *out_offset, bool *out_known) {
    mc_ptr_entry_t e;

    *out_known = mc__ptr_index_find(ptr, &e, out_offset);
    return *out_known && e.ctx == ctx ? &ctx->allocs[e.slot] : nullptr;
}

mc_alloc_t *mc__alloc_table_lookup(mc_ctx_t *ctx, const void *ptr) {
    mc_alloc_t *slot;
    NvU64 off;
    bool known;
    int i;

    if (ptr == nullptr) {
        return nullptr;
    }

    slot = indexed(ctx, ptr, &off, &known);
    if (known) {
        return off == 0 ? slot : nullptr;
    }

    for (i = 0; i < ctx->alloc_len; i++) {
        if (ctx->allocs[i].ptr == ptr) {
            return &ctx->allocs[i];
        }
    }

    return nullptr;
}

mc_alloc_t *mc__alloc_table_find(mc_ctx_t *ctx, const void *ptr, NvU64 *out_offset) {
    uintptr_t p = (uintptr_t)ptr;
    mc_alloc_t *slot;
    bool known;
    int i;

    if (ptr == nullptr) {
        return nullptr;
    }

    slot = indexed(ctx, ptr, out_offset, &known);
    if (known) {
        return slot;
    }

    for (i = 0; i < ctx->alloc_len; i++) {
        uintptr_t base = (uintptr_t)ctx->allocs[i].ptr;
        if (base != 0 && p >= base && p - base < ctx->allocs[i].size) {
            *out_offset = p - base;
            return &ctx->allocs[i];
        }
    }

    return nullptr;
}

typedef struct {
    NvU64 base;
    NvU64 length;
    NvU64 offset;
} mc_uvm_external_segment_t;

/* The UVM ranges a registration of [ptr, ptr + n) maps.  A registration that is
 * page-aligned, or lies in one page, is one range.  Otherwise its head page,
 * its middle and its tail page are ranges of their own, because the head and
 * the tail can be pages another registration shares (segment_shared), and a
 * shared page must be one range (cards/memory/cuMemHostRegister.md,
 * probe memory/mem_host in libcuda-research). */
static int
build_host_register_segments(const void *ptr, size_t n,
                             mc_uvm_external_segment_t segs[MC_UVM_EXTERNAL_SEGMENTS_MAX],
                             int *out_count, NvU64 *out_map_base, NvU64 *out_map_size) {
    uintptr_t user_va;
    uintptr_t user_end;
    uintptr_t map_base;
    uintptr_t map_end;
    uintptr_t page_size;
    uintptr_t page_mask;
    NvU64 map_size;
    int count = 0;

    if (ptr == nullptr || n == 0 || segs == nullptr || out_count == nullptr ||
        out_map_base == nullptr || out_map_size == nullptr) {
        return -1;
    }

    page_size = (uintptr_t)mc__page_bytes();
    if (page_size == 0 || (page_size & (page_size - 1)) != 0) {
        return -1;
    }

    page_mask = page_size - 1;

    user_va = (uintptr_t)ptr;
    if ((uintptr_t)n > UINTPTR_MAX - user_va) {
        return -1;
    }

    user_end = user_va + (uintptr_t)n;
    if (user_end > UINTPTR_MAX - page_mask) {
        return -1;
    }

    map_base = user_va & ~page_mask;
    map_end = (user_end + page_mask) & ~page_mask;
    if (map_end <= map_base) {
        return -1;
    }

    map_size = (NvU64)(map_end - map_base);

    if (((user_va & page_mask) == 0 && (((uintptr_t)n) & page_mask) == 0) ||
        map_size <= page_size) {
        segs[count++] = (mc_uvm_external_segment_t){
            .base = (NvU64)map_base,
            .length = map_size,
            .offset = 0,
        };
    } else {
        segs[count++] = (mc_uvm_external_segment_t){
            .base = (NvU64)map_base,
            .length = (NvU64)page_size,
            .offset = 0,
        };

        if (map_size > 2 * (NvU64)page_size) {
            segs[count++] = (mc_uvm_external_segment_t){
                .base = (NvU64)(map_base + page_size),
                .length = map_size - 2 * (NvU64)page_size,
                .offset = (NvU64)page_size,
            };
        }

        segs[count++] = (mc_uvm_external_segment_t){
            .base = (NvU64)(map_end - page_size),
            .length = (NvU64)page_size,
            .offset = map_size - (NvU64)page_size,
        };
    }

    *out_count = count;
    *out_map_base = (NvU64)map_base;
    *out_map_size = map_size;
    return 0;
}

/* Registrations that start or end inside the same page share that page's
 * UVM range, as libcuda's do: the range lives until the last of them goes
 * (mem_host, cuMemHostRegister/shared-page).  The other registration holding
 * the range at `base`, or nullptr. */
static const mc_alloc_t *segment_sharer(const mc_ctx_t *ctx, const mc_alloc_t *self, NvU64 base) {
    for (int i = 0; i < ctx->alloc_len; i++) {
        const mc_alloc_t *a = &ctx->allocs[i];

        if (a == self || a->ptr == nullptr || a->kind != MC_ALLOC_HOST_REGISTERED) {
            continue;
        }

        for (int j = 0; j < a->uvm_segment_count; j++) {
            if (a->uvm_segment_base[j] == base) {
                return a;
            }
        }
    }

    return nullptr;
}

static bool segment_shared(const mc_ctx_t *ctx, const mc_alloc_t *self, NvU64 base) {
    return segment_sharer(ctx, self, base) != nullptr;
}

void mc__free_registered_uvm_ranges(mc_ctx_t *ctx, const mc_alloc_t *slot) {
    if (ctx == nullptr || slot == nullptr || ctx->uvm_fd < 0) {
        return;
    }

    for (int i = 0; i < slot->uvm_segment_count; i++) {
        NvU64 base = slot->uvm_segment_base[i];
        const mc_alloc_t *keeper = segment_sharer(ctx, slot, base);

        if (keeper == nullptr) {
            mc__host_unshare(base);
            mc__uvm_free_range(ctx->uvm_fd, base, "h_registered");
        } else {
            /* The range outlives this slot's memory handle: a GPU joining
             * later shares it from the registration that keeps it. */
            mc__host_rehandle(base, keeper->h_mem, base - keeper->map_base);
        }
    }
}

/* Fill `slot`, which mc__alloc_table_insert gave, with `fill`, keeping its buffer
 * id, and return the user pointer. */
static void *alloc_commit(mc_ctx_t *ctx, mc_alloc_t *slot, const mc_alloc_t *fill) {
    mc_alloc_t done = *fill;

    done.buffer_id = slot->buffer_id;
    *slot = done;
    mc__ptr_index_add(ctx, slot);
    return slot->ptr;
}

/* ── mc_malloc_device / mc_malloc_host / mc_free ─────────────────────────
 *
 * Both allocators record their result in the ctx-local allocation table
 * so mc_free can find them later.  The difference is whether the
 * allocation has a CPU alias:
 *   - mc_malloc_device: a device block (block.c) mapped with
 *     mc__uvm_map_buffer_range_at at a window address.  The returned pointer
 *     IS the GPU VA; a CPU dereference is UB.  Use for the source of H2D and
 *     destination of D2H when the CPU won't touch it.
 *   - mc_malloc_host: a host block (block.c) of pinned pages in a window,
 *     mapped at the window address, so the CPU VA equals the GPU VA (the
 *     Paper-F1 invariant).  Use for anything the CPU needs to read or write.
 */

/* Device memory, as cuMemAlloc: a device block (mc__block_alloc), RM memory
 * of whole 2 MiB pages mapped at a window VA.  No CPU alias; the returned
 * void * is the GPU VA.  On failure rolls back partial state and returns the
 * failing status, with *out_ptr NULL. */
mc_status_t mc_malloc_device(mc_ctx_t *ctx, size_t n, void **out_ptr) {
    MC_CTX_REQUIRED(ctx);
    /* libcuda refuses allocation from a host function (stream/hostfn.c). */
    if (mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    mc_alloc_t *slot;
    NvU64 gpu_va;
    int block = -1;

    if (out_ptr == nullptr) {
        return MC_EINVAL;
    }

    *out_ptr = nullptr;

    if (n == 0) {
        return MC_EINVAL;
    }

    slot = mc__alloc_table_insert(ctx);
    if (slot == nullptr) {
        MC_ERROR_LOG("mc_malloc_device: allocation table out of memory");
        return MC_EALLOC;
    }

    /* No CPU alias, so no Paper-F1 constraint: the block (block.c) is mapped
     * at a window address, which serves as the GPU VA. */
    gpu_va = mc__block_alloc(ctx, n, MC_BLOCK_DEVICE, &block);
    if (gpu_va == 0) {
        return MC_EALLOC;
    }

    *out_ptr = alloc_commit(ctx, slot,
                            &(mc_alloc_t){
                                .ptr = (void *)(uintptr_t)gpu_va,
                                .h_mem = mc__block_at(ctx, block)->h_mem,
                                .gpu_va = gpu_va,
                                .size = n,
                                .requested = n,
                                .kind = MC_ALLOC_DEVICE_BLOCK,
                                .block = block,
                            });
    return MC_OK;
}

/* measured: A2 615.71.09; varies with the GPU's pitch alignment.
 * libcuda's pitch on an A2 (probes/memory/mem_info, mem_edges): the width
 * rounded up to 512 bytes. */
#define PITCH_ALIGN 512u

mc_status_t mc_malloc_pitch(mc_ctx_t *ctx, size_t width, size_t height, unsigned elem_size,
                            size_t *pitch, void **out_ptr) {
    MC_CTX_REQUIRED(ctx);
    /* libcuda refuses allocation from a host function (stream/hostfn.c). */
    if (mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    size_t rounded;
    size_t n;

    if (out_ptr == nullptr) {
        return MC_EINVAL;
    }

    *out_ptr = nullptr;

    if (pitch == nullptr || width == 0 || height == 0 ||
        (elem_size != 4 && elem_size != 8 && elem_size != 16) ||
        ckd_add(&rounded, width, (size_t)PITCH_ALIGN - 1) ||
        ckd_mul(&n, rounded / PITCH_ALIGN * PITCH_ALIGN, height)) {
        return MC_EINVAL;
    }

    *pitch = rounded / PITCH_ALIGN * PITCH_ALIGN;
    return mc_malloc_device(ctx, n, out_ptr);
}

/* Pinned host memory, as cuMemAllocHost and cuMemHostAlloc(WRITECOMBINED): a
 * host block (mc__block_alloc), cached or write-combined, mapped at its window
 * address, so the pointer is both the CPU VA and the GPU VA.  On failure rolls
 * back partial state and returns the failing status, with *out_ptr NULL. */
static mc_status_t malloc_host_impl(mc_ctx_t *ctx, size_t n, int want_wc, void **out_ptr) {
    mc_alloc_t *slot;
    NvU64 gpu_va;
    int block = -1;

    if (out_ptr == nullptr) {
        return MC_EINVAL;
    }

    *out_ptr = nullptr;

    if (ctx == nullptr || n == 0) {
        return MC_EINVAL;
    }

    slot = mc__alloc_table_insert(ctx);
    if (slot == nullptr) {
        MC_ERROR_LOG("mc_malloc_host: allocation table out of memory");
        return MC_EALLOC;
    }

    gpu_va = mc__block_alloc(ctx, n, want_wc ? MC_BLOCK_HOST_WC : MC_BLOCK_HOST, &block);
    if (gpu_va == 0) {
        return MC_EALLOC;
    }

    *out_ptr = alloc_commit(ctx, slot,
                            &(mc_alloc_t){
                                .ptr = (void *)(uintptr_t)gpu_va,
                                .h_mem = mc__block_at(ctx, block)->h_mem,
                                .gpu_va = gpu_va,
                                .size = n,
                                .requested = n,
                                .kind = MC_ALLOC_HOST_BLOCK,
                                .block = block,
                            });
    return MC_OK;
}

mc_status_t mc_malloc_host(mc_ctx_t *ctx, size_t n, void **out_ptr) {
    MC_CTX_REQUIRED(ctx);
    /* libcuda refuses allocation from a host function (stream/hostfn.c). */
    if (mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    return malloc_host_impl(ctx, n, /*want_wc=*/0, out_ptr);
}

mc_status_t mc_malloc_host_wc(mc_ctx_t *ctx, size_t n, void **out_ptr) {
    MC_CTX_REQUIRED(ctx);
    /* libcuda refuses allocation from a host function (stream/hostfn.c). */
    if (mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    return malloc_host_impl(ctx, n, /*want_wc=*/1, out_ptr);
}

mc_status_t mc_malloc_managed(mc_ctx_t *ctx, size_t n, void **out_ptr) {
    MC_CTX_REQUIRED(ctx);
    /* libcuda refuses allocation from a host function (stream/hostfn.c). */
    if (mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    mc_alloc_t *slot;
    NvU64 va;
    int block = -1;

    if (out_ptr == nullptr) {
        return MC_EINVAL;
    }

    *out_ptr = nullptr;

    if (n == 0) {
        return MC_EINVAL;
    }

    if (ctx->uvm_fd < 0) {
        return MC_EUNSUPPORTED;
    }

    slot = mc__alloc_table_insert(ctx);
    if (slot == nullptr) {
        MC_ERROR_LOG("mc_malloc_managed: allocation table out of memory");
        return MC_EALLOC;
    }

    va = mc__block_alloc(ctx, n, MC_BLOCK_MANAGED, &block);
    if (va == 0) {
        return MC_EALLOC;
    }

    *out_ptr = alloc_commit(ctx, slot,
                            &(mc_alloc_t){
                                .ptr = (void *)(uintptr_t)va,
                                .gpu_va = va,
                                .size = n,
                                .requested = n,
                                .kind = MC_ALLOC_MANAGED,
                                .block = block,
                            });
    return MC_OK;
}

/* The registration flags libmc knows (mc_mem.h); any other bit is MC_EINVAL. */
#define MC_HOST_REGISTER_KNOWN                                                                     \
    (MC_HOST_REGISTER_PORTABLE | MC_HOST_REGISTER_DEVICEMAP | MC_HOST_REGISTER_IOMEMORY |          \
     MC_HOST_REGISTER_READ_ONLY)

/* Whether the device accepts READ_ONLY registrations: CU_DEVICE_ATTRIBUTE_
 * READ_ONLY_HOST_REGISTER_SUPPORTED, which the device table does not source yet.
 * measured: A2 615.71.09; varies with the GPU. */
static bool read_only_register_supported(void) {
    return false;
}

/* What RM's refusal of a registration means: a range it will not map (a read-only or
 * inaccessible mapping, or a flag it rejects) is the caller's argument, as libcuda's
 * INVALID_VALUE (memory/mem_claims_host); anything else is the ioctl's. */
static mc_status_t register_refused(NV_STATUS st) {
    if (st == NV_ERR_INVALID_ADDRESS || st == NV_ERR_INVALID_FLAGS) {
        return MC_EINVAL;
    }

    return MC_EIOCTL;
}

mc_status_t mc_host_register(mc_ctx_t *ctx, void *ptr, size_t n, unsigned flags) {
    MC_CTX_REQUIRED(ctx);
    /* libcuda refuses a registration from a host function (libcuda-research
     * stream/host_func_call, host_register). */
    if (mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    mc_uvm_external_segment_t segs[MC_UVM_EXTERNAL_SEGMENTS_MAX];
    bool created[MC_UVM_EXTERNAL_SEGMENTS_MAX];
    mc_alloc_t *slot;
    NvHandle h_mem = 0;
    NvU64 map_base = 0;
    NvU64 map_size = 0;
    int seg_count = 0;
    int mapped_count = 0;
    NV_STATUS st;
    int i;

    if (ptr == nullptr || n == 0) {
        return MC_EINVAL;
    }

    if ((flags & ~MC_HOST_REGISTER_KNOWN) != 0) {
        return MC_EINVAL;
    }

    if ((flags & MC_HOST_REGISTER_READ_ONLY) != 0 && !read_only_register_supported()) {
        return MC_EUNSUPPORTED;
    }

    if (ctx->uvm_fd < 0) {
        return MC_EINTERNAL;
    }

    /* Measured for a registered pointer (memory/mem_claims_host); other kinds are not. */
    if (mc__alloc_table_lookup(ctx, ptr) != nullptr) {
        MC_WARN_LOG("mc_host_register(%p): pointer already tracked", ptr);
        return MC_EHOST_MEMORY_ALREADY_REGISTERED;
    }

    slot = mc__alloc_table_insert(ctx);
    if (slot == nullptr) {
        MC_ERROR_LOG("mc_host_register: allocation table out of memory");
        return MC_EALLOC;
    }

    if (build_host_register_segments(ptr, n, segs, &seg_count, &map_base, &map_size) != 0) {
        return MC_EINVAL;
    }

    if ((flags & MC_HOST_REGISTER_IOMEMORY) != 0) {
        st = mc__rm_alloc_os_descriptor_io_at(ctx->dev_fd, ctx->h_client, ctx->h_device, map_base,
                                              map_size, &h_mem);
    } else {
        st = mc__rm_alloc_os_descriptor_at(ctx->dev_fd, ctx->h_client, ctx->h_device, map_base,
                                           map_size, &h_mem);
    }

    if (st != NV_OK) {
        return register_refused(st);
    }

    for (i = 0; i < seg_count; i++) {
        created[i] = !segment_shared(ctx, slot, segs[i].base);
        if (created[i] &&
            mc__uvm_map_buffer_range_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                        h_mem, segs[i].base, segs[i].length, segs[i].offset,
                                        "h_registered") != NV_OK) {
            goto rollback;
        }

        mapped_count++;
        if (created[i] && mc__host_share(ctx->gpu, h_mem, segs[i].base, segs[i].length,
                                         segs[i].offset) != NV_OK) {
            goto rollback;
        }
    }

    slot->ptr = ptr;
    slot->h_mem = h_mem;
    slot->gpu_va = (NvU64)(uintptr_t)ptr;
    slot->size = (NvU64)n;
    slot->requested = (NvU64)n;
    slot->kind = MC_ALLOC_HOST_REGISTERED;
    slot->block_id = mc__next_id();
    slot->map_base = map_base;
    slot->map_size = map_size;
    slot->uvm_segment_count = seg_count;
    for (i = 0; i < seg_count; i++) {
        slot->uvm_segment_base[i] = segs[i].base;
    }

    mc__ptr_index_add(ctx, slot);
    MC_DEBUG_LOG(
        "mc_host_register: ptr=%p size=0x%zx map_base=0x%llx map_size=0x%llx segments=%d h=0x%x",
        ptr, n, (unsigned long long)map_base, (unsigned long long)map_size, seg_count, h_mem);
    return MC_OK;

rollback:
    for (i = mapped_count; i > 0; i--) {
        if (created[i - 1]) {
            mc__host_unshare(segs[i - 1].base);
            mc__uvm_free_range(ctx->uvm_fd, segs[i - 1].base, "h_registered_rollback");
        }
    }

    mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, h_mem, "h_registered_rollback");
    return MC_EIOCTL;
}

mc_status_t mc_host_get_flags(mc_ctx_t *ctx, const void *ptr, unsigned *flags) {
    MC_CTX_REQUIRED(ctx);
    NvU64 off = 0;
    const mc_alloc_t *slot;

    if (flags == nullptr) {
        return MC_EINVAL;
    }

    slot = mc__alloc_table_find(ctx, ptr, &off);
    if (slot == nullptr || off >= slot->requested || slot->kind == MC_ALLOC_DEVICE_BLOCK ||
        slot->kind == MC_ALLOC_MEMPOOL) {
        return MC_EINVAL;
    }

    *flags = MC_HOST_DEVICEMAP;
    if (slot->kind == MC_ALLOC_HOST_BLOCK &&
        mc__block_at(ctx, slot->block)->kind == MC_BLOCK_HOST_WC) {
        *flags |= MC_HOST_WRITECOMBINED;
    }

    return MC_OK;
}

/* Whether mc__alloc_release frees the slot's RM handle itself.  A block or a pool
 * owns the memory of its pieces and frees it with the block or the pool. */
static bool frees_own_handle(mc_alloc_kind_t kind) {
    return kind != MC_ALLOC_DEVICE_BLOCK && kind != MC_ALLOC_HOST_BLOCK &&
           kind != MC_ALLOC_MANAGED && kind != MC_ALLOC_MEMPOOL;
}

void mc__alloc_release(mc_ctx_t *ctx, mc_alloc_t *slot, bool vas_live) {
    /* The GPU mapping first, so its PTEs go before the memory behind them;
     * then a host allocation's PROT_NONE range from the VA pool; then the RM
     * memory. */
    if (slot->alias != 0) {
        const mc_block_t *b = mc__block_at(ctx, slot->block);

        if (vas_live) {
            mc__uvm_free_range(ctx->uvm_fd, slot->alias, "stream alias");
        }

        mc__va_pool_unmap((void *)(uintptr_t)slot->alias, b->size);
    }

    switch (slot->kind) {
    case MC_ALLOC_DEVICE_BLOCK:
    case MC_ALLOC_HOST_BLOCK:
    case MC_ALLOC_MANAGED:
        /* The block owns the RM memory and the window owns the address space. */
        if (vas_live) {
            mc__block_free(ctx, slot->block, slot->gpu_va, slot->size);
        }

        break;
    case MC_ALLOC_HOST_REGISTERED:
        /* The caller owns the memory: unmap the ranges, never the pages. */
        mc__free_registered_uvm_ranges(ctx, slot);
        break;
    case MC_ALLOC_MEMPOOL:
        /* The pool owns the memory and releases it at teardown. */
        if (vas_live) {
            mc__mempool_free_now(ctx, slot);
        }

        break;
    case MC_ALLOC_NONE:
        break;
    }

    if (frees_own_handle(slot->kind) && slot->h_mem != 0) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, slot->h_mem, "user_mem");
    }

    mc__ptr_index_remove(slot->ptr);
    memset(slot, 0, sizeof(*slot));
}

/* The GPU VA backing a pointer returned by mc_malloc_*, as
 * cuMemHostGetDevicePointer (mc_mem.h). */
NvU64 mc__alloc_alias(mc_ctx_t *ctx, mc_alloc_t *slot) {
    const mc_block_t *b = mc__block_at(ctx, slot->block);
    void *base;

    if (slot->alias != 0) {
        return slot->alias;
    }

    base = mc__va_alias_reserve(b->size, "stream alias");
    if (base == nullptr) {
        return 0;
    }

    if (mc__uvm_map_buffer_range_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                    b->h_mem, (NvU64)(uintptr_t)base, b->size, 0,
                                    "stream alias") != NV_OK) {
        mc__va_pool_unmap(base, b->size);
        return 0;
    }

    slot->alias = (NvU64)(uintptr_t)base;
    return slot->alias;
}

mc_status_t mc_gpu_va(mc_ctx_t *ctx, const void *user_ptr, unsigned flags, uint64_t *out_gpu_va) {
    MC_CTX_REQUIRED(ctx);
    const mc_alloc_t *slot;
    mc_ptr_entry_t e;
    NvU64 off = 0;

    if (out_gpu_va == nullptr) {
        return MC_EINVAL;
    }

    *out_gpu_va = 0;

    if (user_ptr == nullptr || flags != 0) {
        return MC_EINVAL;
    }

    slot = mc__alloc_table_lookup(ctx, user_ptr);
    if (slot != nullptr) {
        *out_gpu_va = slot->gpu_va;
        return MC_OK;
    }

    /* Another context's pinned or registered pointer, which libcuda answers from any
     * context (memory/mem_claims_host, other-ctx): the process index, exact base only. */
    if (!mc__ptr_index_find(user_ptr, &e, &off) || off != 0) {
        return MC_EINVAL;
    }

    *out_gpu_va = e.gpu_va;
    return MC_OK;
}

/* As cuMemGetAddressRange, measured on an A2: answered from the table, the
 * range is [ptr, ptr + requested) for every kind of allocation, a pointer no
 * allocation holds is MC_ENOTFOUND (memory/mem_pointer), and a refusal zeroes
 * both outputs. */
mc_status_t mc_mem_get_address_range(mc_ctx_t *ctx, const void *ptr, void **out_base,
                                     size_t *out_size) {
    MC_CTX_REQUIRED(ctx);
    NvU64 offset = 0;
    const mc_alloc_t *slot = mc__alloc_table_find(ctx, ptr, &offset);

    /* The table's size can run to a page past what was asked for. */
    if (slot != nullptr && offset >= slot->requested) {
        slot = nullptr;
    }

    if (out_base != nullptr) {
        *out_base = slot != nullptr ? slot->ptr : nullptr;
    }

    if (out_size != nullptr) {
        *out_size = slot != nullptr ? (size_t)slot->requested : 0;
    }

    return slot != nullptr ? MC_OK : MC_ENOTFOUND;
}
