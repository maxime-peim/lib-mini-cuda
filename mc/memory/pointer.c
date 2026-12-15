/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/pointer.c — mc_pointer_get_attribute(s) and mc_pointer_set_attribute:
 * what libmc's allocation table says about a pointer, as
 * cuPointerGetAttribute(s) answers, and the one attribute a caller sets.
 *
 * libcuda, measured on an A2 (615.71.09, probes/memory/mem_pointer), answers
 * every attribute from its own table, with no driver call:
 *   - the range is the requested size; the mapping is the driver object
 *     holding the memory (the block of a device or pinned host piece, the
 *     pages of a registration);
 *   - P2P tokens are the VA-space token REGISTER_VA_SPACE returned, for
 *     device memory only; GPUDirect RDMA capability is 1 for device memory;
 *   - a single query refuses an unknown pointer and leaves `out` alone, and
 *     refuses an attribute the memory lacks with zeros written;
 *   - a batch takes an unknown pointer, writing defaults, reads a missing
 *     host pointer as 0, and refuses P2P tokens outright.
 */
#include "memory/pointer.h"

#include "context/context.h"
#include "memory/alloc.h"
#include "memory/block.h"
#include "memory/pool/mempool.h"
#include "memory/ptr_index.h"

#include <mc/mc.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Everything one pointer answers, for each attribute libmc supports. */
typedef struct {
    bool known; /* an allocation contains the pointer */
    uint32_t is_managed;
    uint32_t memory_type;
    uint64_t device_ptr;
    uint64_t host_ptr;
    bool has_host;
    uint32_t sync_memops;
    bool has_tokens; /* a device block registered with the P2P object */
    uint32_t va_space_token;
    int32_t ordinal;
    uint64_t range_start;
    uint64_t range_size;
    uint32_t mapped;
    uint32_t rdma;
    uint64_t mapping_base;
    uint64_t mapping_size;
    uint64_t context;
    uint64_t buffer_id;
    uint64_t block_id;
    uint32_t device_only; /* legacy IPC and hardware decompression */
    uint64_t handle_types;
    uint64_t mempool;
} facts_t;

void mc__pointer_snapshot(mc_ctx_t *ctx, const mc_alloc_t *slot, mc_ptr_snapshot_t *out) {
    *out = (mc_ptr_snapshot_t){.alloc = *slot, .ordinal = ctx->device_index};
    /* A block piece's memory block is its block (block.c). */
    if (slot->kind == MC_ALLOC_DEVICE_BLOCK || slot->kind == MC_ALLOC_HOST_BLOCK ||
        slot->kind == MC_ALLOC_MANAGED) {
        const mc_block_t *block = mc__block_at(ctx, slot->block);

        out->block_id = block->id;
        out->block_va = block->va;
        out->block_size = block->size;
        out->block_registered = block->registered;
        out->va_space_token = (uint32_t)ctx->p2p_va_space_token;
    }
}

/* What libmc knows of `ptr`: from `ctx`'s own table, or, for another
 * context's pointer or with no context, from the process's index, as libcuda
 * answers from any context or none (probes/memory/mem_pointer_xctx). */
static facts_t facts_of(mc_ctx_t *ctx, const void *ptr) {
    uint64_t p = (uint64_t)(uintptr_t)ptr;
    /* What libcuda's batch writes for a pointer it does not know. */
    facts_t f = {.device_ptr = p, .host_ptr = p, .has_host = true, .ordinal = -1};
    NvU64 off = 0;
    const mc_alloc_t *own = ctx != nullptr ? mc__alloc_table_find(ctx, ptr, &off) : nullptr;
    mc_ptr_entry_t e;
    const mc_ptr_snapshot_t *s;
    const mc_alloc_t *slot;
    const void *owner;

    if (own != nullptr) {
        mc__pointer_snapshot(ctx, own, &e.snap);
        owner = ctx;
    } else if (mc__ptr_index_find(ptr, &e, &off)) {
        owner = e.ctx;
    } else {
        return f;
    }

    s = &e.snap;
    slot = &s->alloc;
    if (off >= slot->requested) {
        return f;
    }

    bool managed = slot->kind == MC_ALLOC_MANAGED;
    bool device = slot->kind == MC_ALLOC_DEVICE_BLOCK || slot->kind == MC_ALLOC_MEMPOOL;
    f = (facts_t){
        .known = true,
        .is_managed = managed,
        /* Managed memory is device memory with a host pointer. */
        .memory_type = device || managed ? MC_MEMORY_TYPE_DEVICE : MC_MEMORY_TYPE_HOST,
        .device_ptr = slot->gpu_va + off,
        .host_ptr = device ? 0 : p,
        .has_host = !device,
        .ordinal = s->ordinal,
        .range_start = (uint64_t)(uintptr_t)slot->ptr,
        .range_size = slot->requested,
        .mapped = 1,
        /* 0 until set, or until a P2P tokens query sets it (memory/mem_claims_pointer). */
        .sync_memops = slot->sync_memops,
        .mapping_base = (uint64_t)(uintptr_t)slot->ptr,
        .mapping_size = slot->size,
        /* libcuda names no context for pool memory, and only cuMemAlloc's is
         * IPC- and decompression-capable, even on an A2. */
        .context = slot->kind == MC_ALLOC_MEMPOOL ? 0 : (uint64_t)(uintptr_t)owner,
        .buffer_id = slot->buffer_id,
        .block_id = slot->block_id,
        .device_only = slot->kind == MC_ALLOC_DEVICE_BLOCK,
    };

    /* A block piece's memory block is its block, a pool piece's is its chunk
     * (mempool_share.c); the rest are their own (alloc.c). */
    if (slot->kind == MC_ALLOC_DEVICE_BLOCK || slot->kind == MC_ALLOC_HOST_BLOCK || managed) {
        f.block_id = s->block_id;
        f.mapping_base = s->block_va;
        f.mapping_size = s->block_size;
        f.va_space_token = s->va_space_token;
        if (managed) {
            /* Tokens, though the range is not registered for RDMA. */
            f.has_tokens = true;
        } else {
            f.has_tokens = s->block_registered;
            f.rdma = s->block_registered;
        }
    } else if (slot->kind == MC_ALLOC_MEMPOOL) {
        f.block_id = mc__mempool_block_id(slot, off);
        f.handle_types = mc__mempool_handle_types(slot->mempool);
        f.mempool = (uint64_t)(uintptr_t)slot->mempool;
    } else if (slot->kind == MC_ALLOC_HOST_REGISTERED) {
        f.mapping_base = slot->map_base;
        f.mapping_size = slot->map_size;
    }

    return f;
}

static void put32(void *out, uint32_t v) {
    memcpy(out, &v, sizeof(v));
}

static void put64(void *out, uint64_t v) {
    memcpy(out, &v, sizeof(v));
}

/* Write `attr` of `f` to `out`, under the single-query rules or, when
 * `batch`, the batch ones. */
static mc_status_t put(const facts_t *f, mc_pointer_attr_t attr, void *out, bool batch) {
    switch (attr) {
    case MC_POINTER_ATTR_MEMORY_TYPE:
        put32(out, f->memory_type);
        return MC_OK;
    case MC_POINTER_ATTR_DEVICE_POINTER:
        put64(out, f->device_ptr);
        return MC_OK;
    case MC_POINTER_ATTR_HOST_POINTER:
        put64(out, f->host_ptr);
        return f->has_host || batch ? MC_OK : MC_EINVAL;
    case MC_POINTER_ATTR_P2P_TOKENS:
        if (batch) {
            return MC_EINVAL;
        }

        /* The two fields only, as libcuda writes them: the padding is left. */
        put64((char *)out + offsetof(mc_pointer_p2p_tokens_t, p2p_token), 0);
        put32((char *)out + offsetof(mc_pointer_p2p_tokens_t, va_space_token),
              f->has_tokens ? f->va_space_token : 0);
        return f->has_tokens ? MC_OK : MC_EINVAL;
    case MC_POINTER_ATTR_SYNC_MEMOPS:
        put32(out, f->sync_memops);
        return MC_OK;
    case MC_POINTER_ATTR_IS_MANAGED:
        put32(out, f->is_managed);
        return MC_OK;
    case MC_POINTER_ATTR_DEVICE_ORDINAL:
        put32(out, (uint32_t)f->ordinal);
        return MC_OK;
    case MC_POINTER_ATTR_RANGE_START:
        if (f->known) {
            put64(out, f->range_start);
        }

        return MC_OK;
    case MC_POINTER_ATTR_RANGE_SIZE:
        if (f->known) {
            put64(out, f->range_size);
        }

        return MC_OK;
    case MC_POINTER_ATTR_MAPPED:
        put32(out, f->mapped);
        return MC_OK;
    case MC_POINTER_ATTR_GPUDIRECT_RDMA_CAPABLE:
        put32(out, f->rdma);
        return MC_OK;
    case MC_POINTER_ATTR_ACCESS_FLAGS:
        put32(out, MC_POINTER_ACCESS_READWRITE);
        return MC_OK;
    case MC_POINTER_ATTR_MAPPING_SIZE:
        put64(out, f->mapping_size);
        return MC_OK;
    case MC_POINTER_ATTR_MAPPING_BASE:
        put64(out, f->mapping_base);
        return MC_OK;
    case MC_POINTER_ATTR_CONTEXT:
        put64(out, f->context);
        return MC_OK;
    case MC_POINTER_ATTR_BUFFER_ID:
        put64(out, f->buffer_id);
        return MC_OK;
    case MC_POINTER_ATTR_MEMORY_BLOCK_ID:
        put64(out, f->block_id);
        return MC_OK;
    case MC_POINTER_ATTR_IS_LEGACY_IPC_CAPABLE:
    case MC_POINTER_ATTR_HW_DECOMPRESS_CAPABLE:
        put32(out, f->device_only);
        return MC_OK;
    case MC_POINTER_ATTR_ALLOWED_HANDLE_TYPES:
        put64(out, f->handle_types);
        return MC_OK;
    case MC_POINTER_ATTR_MEMPOOL_HANDLE:
        put64(out, f->mempool);
        return MC_OK;
    }

    return MC_EUNSUPPORTED;
}

/* Store SYNC_MEMOPS on the allocation holding `ptr`: in `ctx`'s table, or with
 * no context in the pointer's owner's, as libcuda's (memory/mem_states, no_ctx).
 * Another context's table is not written from a context that does not own it
 * (mc.h: contexts on different threads). */
static mc_status_t set_sync_memops(mc_ctx_t *ctx, const void *ptr, uint32_t v) {
    NvU64 off = 0;
    mc_alloc_t *slot;

    if (ctx == nullptr) {
        ctx = mc__ptr_index_owner(ptr);
    }

    slot = ctx != nullptr ? mc__alloc_table_find(ctx, ptr, &off) : nullptr;

    if (slot == nullptr || off >= slot->requested) {
        return MC_EINVAL;
    }

    slot->sync_memops = v != 0;
    mc__ptr_index_update(ctx, slot);
    return MC_OK;
}

mc_status_t mc_pointer_get_attribute(mc_ctx_t *ctx, const void *ptr, mc_pointer_attr_t attr,
                                     void *out) {
    MC_CTX_GUARD(ctx);
    facts_t f;
    mc_status_t st;

    if (out == nullptr) {
        return MC_EINVAL;
    }

    /* A device pointer is the current context's to give; libcuda refuses it
     * with no context, and answers the rest. */
    if (ctx == nullptr && attr == MC_POINTER_ATTR_DEVICE_POINTER) {
        return MC_ECONTEXT;
    }

    f = facts_of(ctx, ptr);
    if (!f.known) {
        return MC_EINVAL;
    }

    st = put(&f, attr, out, false);
    /* Tokens given set SYNC_MEMOPS, as libcuda's do: memory/mem_claims_pointer,
     * `p2p-tokens/device`, reads 0 before and 1 after.  Asked from a context
     * that does not own the pointer, the owner's table is left alone (not
     * measured). */
    if (st == MC_OK && attr == MC_POINTER_ATTR_P2P_TOKENS) {
        (void)set_sync_memops(ctx, ptr, 1);
    }

    return st;
}

mc_status_t mc_pointer_set_attribute(mc_ctx_t *ctx, const void *ptr, mc_pointer_attr_t attr,
                                     const void *value) {
    MC_CTX_GUARD(ctx);
    uint32_t v;

    if (value == nullptr || attr != MC_POINTER_ATTR_SYNC_MEMOPS) {
        return MC_EINVAL;
    }

    memcpy(&v, value, sizeof(v));
    return set_sync_memops(ctx, ptr, v);
}

mc_status_t mc_pointer_get_attributes(mc_ctx_t *ctx, const void *ptr, unsigned count,
                                      const mc_pointer_attr_t *attrs, void **data) {
    MC_CTX_GUARD(ctx);
    facts_t f;

    if (count > 0 && (attrs == nullptr || data == nullptr)) {
        return MC_EINVAL;
    }

    f = facts_of(ctx, ptr);
    for (unsigned i = 0; i < count; i++) {
        mc_status_t st = put(&f, attrs[i], data[i], true);

        if (st != MC_OK) {
            return st;
        }
    }

    return MC_OK;
}
