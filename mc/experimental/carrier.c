/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/carrier.c — memory in the carrier VA spaces, and copies
 * between it (mc_carrier_*, mc_experimental.h).
 *
 * A carrier allocation is RM memory mapped into the carrier's
 * FERMI_VASPACE_A, where RM picks the GPU VA: device memory is vidmem and its
 * pointer is that GPU VA, host memory is sysmem with a kernel-chosen CPU VA
 * that differs from it.  The allocations are kept here, in struct mc_ext,
 * not in the context's allocation table, so the stable calls never see them.
 * A copy runs on the carrier's host-authored copy channel, outside any
 * stream.
 */

#include "experimental/carrier.h"

#include "base/log.h"
#include "base/page.h"
#include "channel/sync.h"
#include "context/context.h"
#include "driver/rm.h"
#include "experimental/carrier_vas.h"
#include "gpu/vaspace.h"
#include "stream/memcpy.h"
#include "stream/stream.h"

#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>

static bool is_carrier(mc_vas_t vas) {
    return vas == MC_VAS_SYSMEM_CARRIER || vas == MC_VAS_FB_CARRIER;
}

/* The allocation holding `p`, and p's offset in it in *off; null if none. */
static struct mc_carrier_alloc *find(mc_ctx_t *ctx, const void *p, NvU64 *off) {
    uintptr_t at = (uintptr_t)p;

    if (ctx->ext == nullptr || p == nullptr) {
        return nullptr;
    }

    for (int i = 0; i < ctx->ext->carrier_len; i++) {
        struct mc_carrier_alloc *a = &ctx->ext->carriers[i];
        uintptr_t base = (uintptr_t)a->ptr;

        if (a->ptr != nullptr && at >= base && at - base < a->size) {
            *off = at - base;
            return a;
        }
    }

    return nullptr;
}

/* A free slot, growing the table when it has none. */
static struct mc_carrier_alloc *take_slot(struct mc_ext *ext) {
    struct mc_carrier_alloc *grown;
    int cap;

    for (int i = 0; i < ext->carrier_len; i++) {
        if (ext->carriers[i].ptr == nullptr) {
            return &ext->carriers[i];
        }
    }

    if (ext->carrier_len == ext->carrier_cap) {
        cap = ext->carrier_cap != 0 ? ext->carrier_cap * 2 : 16;
        grown = realloc(ext->carriers, (size_t)cap * sizeof(*grown));
        if (grown == nullptr) {
            return nullptr;
        }

        ext->carriers = grown;
        ext->carrier_cap = cap;
    }

    ext->carriers[ext->carrier_len] = (struct mc_carrier_alloc){};
    return &ext->carriers[ext->carrier_len++];
}

/* Release one allocation: its carrier mapping while the VA space lives, then
 * a host allocation's CPU mapping, then the RM memory. */
static void release(mc_ctx_t *ctx, struct mc_carrier_alloc *a, bool vas_live) {
    if (vas_live) {
        mc__va_space_release_carrier(ctx, &ctx->ext->vas[a->vas], a->h_mem);
    }

    if (a->host) {
        mc__va_pool_unmap(a->ptr, a->size);
    }

    if (a->h_mem != 0 && ctx->ctl_fd >= 0) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, a->h_mem, "carrier_mem");
    }

    memset(a, 0, sizeof(*a));
}

/* Whole pages: the carrier maps nothing smaller.  An overflowing size fails
 * the caller's bound. */
static size_t page_round(size_t n) {
    size_t end;

    if (ckd_add(&end, n, mc__page_bytes() - 1)) {
        return SIZE_MAX;
    }

    return (size_t)mc__align_down(end, mc__page_bytes());
}

typedef enum {
    CARRIER_DEVICE,
    CARRIER_HOST,
    CARRIER_HOST_WC
} carrier_kind_t;

static mc_status_t carrier_malloc(mc_ctx_t *ctx, mc_vas_t vas, size_t requested,
                                  carrier_kind_t kind, void **out_ptr) {
    size_t n = page_round(requested);
    struct mc_carrier_alloc *slot;
    void *cpu = nullptr;
    NvHandle h_mem = 0;
    NvU64 gpu_va;

    if (out_ptr == nullptr) {
        return MC_EINVAL;
    }

    *out_ptr = nullptr;

    if (ctx == nullptr || requested == 0 || n > MC_MAX_TRANSFER_SIZE || !is_carrier(vas)) {
        return MC_EINVAL;
    }

    if (ctx->ext == nullptr || ctx->ext->vas[vas].h_vaspace == 0) {
        return MC_EUNSUPPORTED;
    }

    slot = take_slot(ctx->ext);
    if (slot == nullptr) {
        return MC_EALLOC;
    }

    switch (kind) {
    case CARRIER_DEVICE:
        gpu_va = mc__va_space_alloc_vidmem(ctx, &ctx->ext->vas[vas], n, &h_mem);
        cpu = (void *)(uintptr_t)gpu_va;
        break;
    case CARRIER_HOST_WC:
        gpu_va = mc__va_space_alloc_scratch_wc(ctx, &ctx->ext->vas[vas], n, &h_mem, &cpu);
        break;
    default:
        gpu_va = mc__va_space_alloc_scratch(ctx, &ctx->ext->vas[vas], n, &h_mem, &cpu);
        break;
    }

    if (gpu_va == 0) {
        return MC_EALLOC;
    }

    *slot = (struct mc_carrier_alloc){
        .ptr = cpu,
        .gpu_va = gpu_va,
        .size = n,
        .h_mem = h_mem,
        .vas = vas,
        .host = kind != CARRIER_DEVICE,
    };
    *out_ptr = cpu;
    return MC_OK;
}

mc_status_t mc_carrier_malloc_device(mc_ctx_t *ctx, mc_vas_t vas, size_t n, void **out_ptr) {
    MC_CTX_GUARD(ctx);
    return carrier_malloc(ctx, vas, n, CARRIER_DEVICE, out_ptr);
}

mc_status_t mc_carrier_malloc_host(mc_ctx_t *ctx, mc_vas_t vas, size_t n, void **out_ptr) {
    MC_CTX_GUARD(ctx);
    return carrier_malloc(ctx, vas, n, CARRIER_HOST, out_ptr);
}

mc_status_t mc_carrier_malloc_host_wc(mc_ctx_t *ctx, mc_vas_t vas, size_t n, void **out_ptr) {
    MC_CTX_GUARD(ctx);
    return carrier_malloc(ctx, vas, n, CARRIER_HOST_WC, out_ptr);
}

mc_status_t mc_carrier_free(mc_ctx_t *ctx, void *p) {
    MC_CTX_GUARD(ctx);
    struct mc_carrier_alloc *a;
    NvU64 off = 0;
    mc_status_t rc;

    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    if (p == nullptr) {
        return MC_OK;
    }

    a = find(ctx, p, &off);
    if (a == nullptr || off != 0) {
        return MC_EINVAL;
    }

    /* As mc_free: the copies queued on the carrier may still use it. */
    rc = mc__ctx_wait_idle(ctx);
    if (rc != MC_OK) {
        return rc;
    }

    release(ctx, a, true);
    return MC_OK;
}

mc_status_t mc_carrier_gpu_va(mc_ctx_t *ctx, const void *p, uint64_t *out_gpu_va) {
    MC_CTX_GUARD(ctx);
    const struct mc_carrier_alloc *a;
    NvU64 off = 0;

    if (out_gpu_va == nullptr) {
        return MC_EINVAL;
    }

    *out_gpu_va = 0;
    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    a = find(ctx, p, &off);
    if (a == nullptr) {
        return MC_EINVAL;
    }

    *out_gpu_va = a->gpu_va + off;
    return MC_OK;
}

mc_status_t mc__carrier_resolve(mc_ctx_t *ctx, const void *dst, const void *src, size_t n,
                                mc_vas_t *vas, NvU64 *dst_gpu_va, NvU64 *src_gpu_va) {
    const struct mc_carrier_alloc *d;
    const struct mc_carrier_alloc *s;
    NvU64 doff = 0;
    NvU64 soff = 0;

    if (ctx == nullptr || n == 0 || n > MC_MAX_TRANSFER_SIZE) {
        return MC_EINVAL;
    }

    d = find(ctx, dst, &doff);
    s = find(ctx, src, &soff);
    if (d == nullptr || s == nullptr) {
        MC_WARN_LOG("mc_carrier_memcpy: src=%p dst=%p — at least one pointer is not inside an "
                    "allocation from mc_carrier_malloc_*",
                    src, dst);
        return MC_EINVAL;
    }

    if (d->vas != s->vas) {
        MC_WARN_LOG("mc_carrier_memcpy: src in VAS %d, dst in VAS %d; both must share a carrier",
                    (int)s->vas, (int)d->vas);
        return MC_EINVAL;
    }

    if (d->size - doff < n || s->size - soff < n) {
        MC_WARN_LOG("mc_carrier_memcpy: %zu bytes run past the buffer", n);
        return MC_EINVAL;
    }

    *vas = s->vas;
    *dst_gpu_va = d->gpu_va + doff;
    *src_gpu_va = s->gpu_va + soff;
    return MC_OK;
}

/* Queue the copy on the carrier's host channel; *out_ch is that channel. */
static mc_status_t carrier_copy(mc_ctx_t *ctx, void *dst, const void *src, size_t n,
                                mc_channel_t **out_ch) {
    NvU64 dst_va;
    NvU64 src_va;
    mc_vas_t vas;
    mc_status_t rc = mc__carrier_resolve(ctx, dst, src, n, &vas, &dst_va, &src_va);

    if (rc != MC_OK) {
        return rc;
    }

    *out_ch = mc__ext_host_dma(ctx, vas);
    if (*out_ch == nullptr) {
        return MC_EUNSUPPORTED;
    }

    return mc__channel_copy(ctx, *out_ch, dst_va, src_va, n);
}

mc_status_t mc_carrier_memcpy(mc_ctx_t *ctx, void *dst, const void *src, size_t n) {
    MC_CTX_GUARD(ctx);
    mc_channel_t *ch = nullptr;
    mc_status_t rc = carrier_copy(ctx, dst, src, n, &ch);

    return rc != MC_OK ? rc : mc__channel_wait(ch, ch->sema_payload);
}

mc_status_t mc_carrier_memcpy_async(mc_ctx_t *ctx, void *dst, const void *src, size_t n) {
    MC_CTX_GUARD(ctx);
    mc_channel_t *ch = nullptr;

    return carrier_copy(ctx, dst, src, n, &ch);
}

mc_status_t mc_carrier_rm_vaspace(const mc_ctx_t *ctx, mc_vas_t vas, uint32_t *out_handle) {
    MC_CTX_GUARD(ctx);
    if (out_handle == nullptr) {
        return MC_EINVAL;
    }

    *out_handle = 0;
    if (ctx == nullptr || !is_carrier(vas)) {
        return MC_EINVAL;
    }

    if (ctx->ext != nullptr) {
        *out_handle = ctx->ext->vas[vas].h_vaspace;
    }

    return MC_OK;
}

void mc__carrier_reap(mc_ctx_t *ctx) {
    if (ctx->ext == nullptr) {
        return;
    }

    for (int i = 0; i < ctx->ext->carrier_len; i++) {
        if (ctx->ext->carriers[i].ptr != nullptr) {
            release(ctx, &ctx->ext->carriers[i], false);
        }
    }

    free(ctx->ext->carriers);
    ctx->ext->carriers = nullptr;
    ctx->ext->carrier_len = 0;
    ctx->ext->carrier_cap = 0;
}
