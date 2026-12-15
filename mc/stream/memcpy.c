/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/memcpy.c — mc_memcpy and mc_memcpy_async: the public copy entry
 * points.  mc_memcpy queues the copy and waits for it; mc_memcpy_async queues
 * it and returns.
 *
 * One entry point covers both directions.  Each pointer is looked up in the
 * allocation table, so the function already knows its GPU VA.  The copy runs
 * where libcuda runs it (libcuda-research stream/pool_map; queue_copy below):
 * between host buffers on the CPU, host to device inline on the stream's
 * graphics channel up to MC_INLINE_COPY_MAX bytes and on a copy channel above,
 * device to host on a copy channel, and with device or managed memory on both
 * sides, or managed on either, as a launch of libmc's copy kernel on the
 * graphics channel (its copy object where the kernel cannot be loaded).
 * Either way it is ordered with the stream's work; mc_memcpy uses the default
 * stream.  The
 * research paths queue their carrier copies through mc__channel_copy.
 */

#define _GNU_SOURCE
#include "stream/memcpy.h"

#include "base/log.h"
#include "channel/submit.h"
#include "channel/sync.h"
#include "context/context.h"
#include "hal/methods.h"
#include "memory/alloc.h"
#include "memory/ptr_index.h"
#include "stream/stream.h"

#include <mc/mc_kernel.h>

#include <nvtypes.h>

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* mc_memcpy casts size_t n to uint32_t for the method stream.  It resolves
 * through resolve_copy, whose gate is `n > MC_MAX_TRANSFER_SIZE`, so
 * n <= MC_MAX_TRANSFER_SIZE always.
 * If MC_MAX_TRANSFER_SIZE is ever raised above UINT32_MAX (e.g. to
 * support chunked >4 GiB transfers), the cast will silently
 * truncate and the GPU will copy a tiny size while reading/writing
 * far past the buffer — a memory-corruption foot-gun.  Trip the
 * build before that ships. */
static_assert(MC_MAX_TRANSFER_SIZE <= UINT32_MAX,
              "(uint32_t)n cast in mc_memcpy would truncate; "
              "raise MC_MAX_TRANSFER_SIZE only with a chunking loop");

/* One side of a copy: the size of the allocation it falls in, its offset
 * there, its GPU VA and what kind of memory it is. */
typedef struct {
    NvU64 size;
    NvU64 offset;
    NvU64 gpu_va;
    mc_alloc_kind_t kind;
} copy_end_t;

/* measured: A2 615.71.09; varies with the GPU's memory system.
 * Threads per block of a copy-kernel launch.  A launch gives every element its
 * own thread: a 1 GiB copy runs at 83 GB/s, against 81 with the grid capped at
 * 1024 blocks and libcuda's 84.  A transfer's blocks
 * fit the grid's x limit, 2^31 - 1. */
#define COPY_BLOCK 256u
static_assert(MC_MAX_TRANSFER_SIZE / COPY_BLOCK < (1u << 31), "a copy's grid fits grid_x");

/* Find one side of a copy: in the context's own table, else in another
 * context's allocation, as libcuda finds a pointer from any
 * context (probes/memory/mem_pointer_xctx). */
static bool find_end(mc_ctx_t *ctx, const void *p, copy_end_t *end) {
    NvU64 off;
    const mc_alloc_t *slot = mc__alloc_table_find(ctx, p, &off);
    mc_ptr_entry_t e;

    if (slot != nullptr) {
        *end = (copy_end_t){slot->size, off, slot->gpu_va + off, slot->kind};
        return true;
    }

    if (mc__ptr_index_find(p, &e, &off)) {
        *end = (copy_end_t){e.size, off, e.gpu_va + off, e.snap.alloc.kind};
        return true;
    }

    return false;
}

/* Validate a copy's pointers: each must fall inside an allocation from
 * mc_malloc_* (or mc_host_register), on this context or another, with n bytes
 * left. */
static mc_status_t resolve_copy(mc_ctx_t *ctx, const void *dst_ptr, const void *src_ptr, size_t n,
                                copy_end_t *src, copy_end_t *dst) {
    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    if (n == 0 || n > MC_MAX_TRANSFER_SIZE) {
        return MC_EINVAL;
    }

    if (!find_end(ctx, src_ptr, src) || !find_end(ctx, dst_ptr, dst)) {
        MC_WARN_LOG("mc_memcpy: src=%p dst=%p — at least one pointer is not inside an "
                    "allocation from mc_malloc_*",
                    src_ptr, dst_ptr);
        return MC_EINVAL;
    }

    if (src->size - src->offset < n || dst->size - dst->offset < n) {
        MC_WARN_LOG("mc_memcpy: transfer size %zu runs past the buffer (src %llu of %llu, "
                    "dst %llu of %llu)",
                    n, (unsigned long long)src->offset, (unsigned long long)src->size,
                    (unsigned long long)dst->offset, (unsigned long long)dst->size);
        return MC_EINVAL;
    }

    return MC_OK;
}

/* Queue one CE copy and ring it: on stream `s`'s copy channel, in order
 * with the stream's kernels, or for a null `s` on `ch` alone. */
static mc_status_t enqueue_copy(mc_ctx_t *ctx, mc_stream_t *s, mc_channel_t *ch, NvU64 src_va,
                                NvU64 dst_va, size_t n) {
    uint32_t payload;
    uint32_t *pb;
    mc_status_t rc;

    if (s != nullptr) {
        rc = mc__stream_fault_status(s);
        if (rc != MC_OK) {
            return rc;
        }

        pb = mc__stream_begin(s, ch, &payload);
    } else {
        pb = mc__channel_begin(ch, &payload);
    }

    if (pb == nullptr) {
        return mc__channel_fault_status(ch);
    }

    pb = mc__write_transfer_methods(ch->arch, pb, src_va, dst_va, (uint32_t)n, ch->sema_gpu_va,
                                    payload);
    rc = mc__channel_publish(ch, pb, ctx->vf_doorbell);
    if (rc != MC_OK) {
        MC_WARN_LOG("mc_memcpy: submit failed rc=%d bytes=%zu src_gpu_va=0x%llx "
                    "dst_gpu_va=0x%llx h_channel=0x%x payload=0x%x",
                    rc, n, (unsigned long long)src_va, (unsigned long long)dst_va, ch->h_channel,
                    payload);
    }

    return rc;
}

mc_status_t mc__channel_copy(mc_ctx_t *ctx, mc_channel_t *ch, NvU64 dst_va, NvU64 src_va,
                             size_t n) {
    return enqueue_copy(ctx, nullptr, ch, src_va, dst_va, n);
}

static bool is_host(mc_alloc_kind_t kind) {
    return kind == MC_ALLOC_HOST_BLOCK || kind == MC_ALLOC_HOST_REGISTERED;
}

/* Load libmc's copy kernels into the context, once.  False when the GPU cannot
 * launch them or the load failed, now or before; the copy engine then runs the
 * copy. */
static bool copy_kernels(mc_ctx_t *ctx) {
    static const char *const names[] = {"mc_copy_1", "mc_copy_4", "mc_copy_16"};
    mc_module_t *m = nullptr;
    mc_status_t rc;

    if (ctx->copy_module != nullptr) {
        return true;
    }

    if (ctx->copy_load_failed || ctx->arch->kernels.copy == nullptr ||
        !mc_feature_supported(ctx, MC_FEAT_KERNEL_LAUNCH)) {
        return false;
    }

    rc = mc_module_load_data(ctx, ctx->arch->kernels.copy, ctx->arch->kernels.copy_bytes, &m);
    for (size_t i = 0; rc == MC_OK && i < 3; i++) {
        rc = mc_module_get_function(m, names[i], &ctx->copy_fn[i]);
    }

    if (rc != MC_OK) {
        MC_WARN_LOG("mc_memcpy: copy kernels not loaded (rc=%d); using the copy engine", rc);
        (void)mc_module_unload(m);
        ctx->copy_load_failed = true;
        return false;
    }

    ctx->copy_module = m;
    return true;
}

/* Launch one copy kernel over n elements. */
static mc_status_t launch_copy(mc_function_t *f, mc_stream_t *s, NvU64 dst_va, NvU64 src_va,
                               unsigned long long n) {
    uint32_t grid = (uint32_t)((n + COPY_BLOCK - 1) / COPY_BLOCK);
    void *params[] = {&dst_va, &src_va, &n};

    return mc_launch_kernel(f, grid, 1, 1, COPY_BLOCK, 1, 1, 0, s, params);
}

/* A copy between device or managed memory: the widest kernel both pointers'
 * alignment allows copies the whole elements, mc_copy_1 the bytes left over,
 * on the stream's graphics channel.  Without the kernels, the graphics
 * channel's copy object runs it, as the user chose. */
static mc_status_t device_copy(mc_ctx_t *ctx, mc_stream_t *s, const copy_end_t *src,
                               const copy_end_t *dst, size_t n, mc_channel_t **out_ch) {
    NvU64 align = src->gpu_va | dst->gpu_va;
    unsigned k = (align & 15) == 0 ? 2 : (align & 3) == 0 ? 1 : 0;
    unsigned shift = k * 2;
    size_t body = n >> shift << shift;
    mc_status_t rc = MC_OK;

    *out_ch = mc__stream_gr(s);
    if (!copy_kernels(ctx)) {
        return enqueue_copy(ctx, s, *out_ch, src->gpu_va, dst->gpu_va, n);
    }

    if (body != 0) {
        rc = launch_copy(ctx->copy_fn[k], s, dst->gpu_va, src->gpu_va, body >> shift);
    }

    if (rc == MC_OK && body != n) {
        rc = launch_copy(ctx->copy_fn[0], s, dst->gpu_va + body, src->gpu_va + body, n - body);
    }

    return rc;
}

/* A host-to-device copy small enough to go inline on the stream's graphics
 * channel, as libcuda sends one (stream/pool_map). */
static mc_status_t inline_copy(mc_ctx_t *ctx, mc_stream_t *s, const void *src, NvU64 dst_va,
                               uint32_t n, mc_channel_t **out_ch) {
    mc_channel_t *ch = mc__stream_compute(s);
    struct mc_uvm_extras *ex;
    uint32_t payload;
    uint32_t *pb;
    mc_status_t rc = mc__stream_fault_status(s);

    *out_ch = ch;
    if (rc != MC_OK) {
        return rc;
    }

    if (ch == nullptr) {
        return MC_EIOCTL;
    }

    ex = &ch->x.uvm;
    pb = mc__stream_begin_bytes(s, ch, MC_INLINE_COPY_BYTES(n) + MC_PB_SUBMIT_BYTES, &payload);
    if (pb == nullptr) {
        return mc__channel_fault_status(ch);
    }

    if (!ex->setup_done) {
        pb = mc__compute_write_setup(ctx->arch, ctx->gpu->lmem_window, ctx->gpu->smem_window, pb);
        ex->setup_done = true;
    }

    pb = mc__compute_write_inline(ctx->arch, pb, dst_va, src, n, ch->sema_gpu_va, payload);
    return mc__channel_publish(ch, pb, ctx->vf_doorbell);
}

/* A copy between two host buffers: libcuda submits no GPU work for one
 * (stream/pool_map), so the CPU copies, once the stream's earlier work is
 * done.  Whether libcuda's asynchronous copy waits for that work, or blocks
 * the caller, is not measured: this one waits and blocks.  It is no
 * synchronize: the memory pool's frees stay pending, as they would on the GPU. */
static mc_status_t host_copy(mc_stream_t *s, void *dst, const void *src, size_t n) {
    mc_status_t rc = mc__stream_wait(s);

    if (rc == MC_OK) {
        memcpy(dst, src, n);
    }

    return rc;
}

/* Queue the copy on stream `s` where libcuda runs it (libcuda-research
 * cards/stream/README.md, NVIDIA A2, 615.71.09), and return the channel it
 * went to, null for a copy the CPU made:
 *   - between host buffers: the CPU;
 *   - with device or managed memory on both sides, or managed on either: a
 *     kernel on the graphics channel;
 *   - host to device: inline on the graphics channel up to
 *     MC_INLINE_COPY_MAX bytes, else on the copy TSG to the device;
 *   - device to host: on the copy TSG from the device. */
static mc_status_t queue_copy(mc_ctx_t *ctx, mc_stream_t *s, const copy_end_t *src,
                              const copy_end_t *dst, size_t n, mc_channel_t **out_ch) {
    bool from_host = is_host(src->kind);
    bool to_host = is_host(dst->kind);
    bool managed = src->kind == MC_ALLOC_MANAGED || dst->kind == MC_ALLOC_MANAGED;

    *out_ch = nullptr;
    if (from_host && to_host) {
        /* Host memory's CPU VA is its GPU VA (Paper F1). */
        return host_copy(s, (void *)(uintptr_t)dst->gpu_va, (const void *)(uintptr_t)src->gpu_va,
                         n);
    }

    if (managed || (!from_host && !to_host)) {
        return device_copy(ctx, s, src, dst, n, out_ch);
    }

    if (from_host && n <= MC_INLINE_COPY_MAX && mc__stream_compute(s) != nullptr) {
        return inline_copy(ctx, s, (const void *)(uintptr_t)src->gpu_va, dst->gpu_va, (uint32_t)n,
                           out_ch);
    }

    *out_ch = mc__stream_copy(s, from_host);
    return enqueue_copy(ctx, s, *out_ch, src->gpu_va, dst->gpu_va, n);
}

/* ── mc_memcpy ─────────────────────────────
 *
 * The host queues the copy on the default stream and waits for it.
 */
mc_status_t mc_memcpy(mc_ctx_t *ctx, const void *dst_ptr, const void *src_ptr, size_t n) {
    MC_CTX_GUARD(ctx);
    copy_end_t src;
    copy_end_t dst;
    mc_stream_t *s;
    mc_channel_t *ch;
    mc_status_t rc;

    rc = resolve_copy(ctx, dst_ptr, src_ptr, n, &src, &dst);
    if (rc != MC_OK) {
        return rc;
    }

    s = mc__stream_resolve(ctx, nullptr);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    rc = queue_copy(ctx, s, &src, &dst, n, &ch);
    if (rc != MC_OK || ch == nullptr) {
        return rc;
    }

    return mc__channel_wait(ch, s->last.payload);
}

mc_status_t mc_memcpy_async(mc_ctx_t *ctx, const void *dst_ptr, const void *src_ptr, size_t n,
                            mc_stream_t *stream) {
    MC_CTX_GUARD(ctx);
    copy_end_t src;
    copy_end_t dst;
    mc_stream_t *s;
    mc_channel_t *ch;
    mc_status_t rc;

    rc = resolve_copy(ctx, dst_ptr, src_ptr, n, &src, &dst);
    if (rc != MC_OK) {
        return rc;
    }

    if (mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    return queue_copy(ctx, s, &src, &dst, n, &ch);
}
