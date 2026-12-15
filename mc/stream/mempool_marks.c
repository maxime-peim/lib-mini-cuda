/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/mempool_marks.c — the free markers of stream-ordered memory.  The first
 * stream-ordered allocation or free makes a 2 MiB block of cached system memory
 * in the VA pool, which every stream that allocates or frees gets a 32-bit slot
 * of.  Each free counts on its stream's slot, and the stream's next submission
 * releases the count, so the GPU reports how many of the stream's frees it has
 * run.  The pool (stream/pool.c) reads a stream's frees as run from its channel's
 * semaphore instead, so the block is a record of what libcuda writes, not the
 * source of truth for reuse.
 *
 * libcuda, measured on an A2 (probes/memory/mem_pool_marks_cpu and
 * mem_pool_track in libcuda-research; cards/memory/cuMemAllocAsync.md):
 *   - the block is 2 MiB of NV01_MEMORY_SYSTEM, cached, mapped to the CPU and
 *     to UVM at the same address, among the context's objects;
 *   - a stream's slot is at +0x3ffc of the block, each next one 4 bytes below;
 *     libcuda's behaviour past the last slot of that page is not measured, so a
 *     stream finding none is refused its allocation.
 */

#include "stream/mempool_marks.h"

#include "base/log.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/vaspace.h"
#include "hal/methods.h"
#include "memory/alloc.h"
#include "stream/stream.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* measured: A2 615.71.09; varies with libcuda's marker page: the top slot of
 * a 16 KiB page, so at most 4096 streams. */
#define MARKS_TOP 0x3ffcU
#define MARKS_SLOTS (MARKS_TOP / sizeof(uint32_t) + 1)
#define MARKS_BYTES (2ULL << 20)

/* Release the markers' block, its UVM range first when it has one, then as
 * block releases a write-combined block. */
static void marks_release(mc_ctx_t *ctx, bool mapped) {
    if (mapped) {
        mc__uvm_free_range(ctx->uvm_fd, ctx->marks.va, "free marks");
    }

    mc__rm_unmap_memory(ctx->ctl_fd, ctx->h_client, ctx->h_device, ctx->marks.h_mem,
                        ctx->marks.rm_map);
    mc__va_pool_unmap((void *)(uintptr_t)ctx->marks.va, MARKS_BYTES);
    mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, ctx->marks.h_mem, "free marks");
    free(ctx->marks.count);
    free(ctx->marks.spare);
    memset(&ctx->marks, 0, sizeof(ctx->marks));
}

/* The markers' block: 2 MiB of cached sysmem in the VA pool, mapped for the
 * CPU and through UVM at the same address, as libcuda maps its own at
 * 0x204400000, among its context's objects. */
static bool marks_make(mc_ctx_t *ctx) {
    void *va = mc__va_pool_reserve(MARKS_BYTES, "free marks");

    if (va == nullptr) {
        return false;
    }

    ctx->marks.count = calloc(MARKS_SLOTS, sizeof(*ctx->marks.count));
    ctx->marks.spare = calloc(MARKS_SLOTS, sizeof(*ctx->marks.spare));
    if (ctx->marks.count == nullptr || ctx->marks.spare == nullptr ||
        mc__rm_alloc_sysmem_block_at(ctx->ctl_fd, ctx->h_client, ctx->h_device,
                                     (NvU64)(uintptr_t)va, MARKS_BYTES, false, &ctx->marks.h_mem,
                                     &ctx->marks.rm_map) != NV_OK) {
        free(ctx->marks.count);
        free(ctx->marks.spare);
        memset(&ctx->marks, 0, sizeof(ctx->marks));
        mc__va_pool_unmap(va, MARKS_BYTES);
        return false;
    }

    ctx->marks.va = (NvU64)(uintptr_t)va;
    if (mc__uvm_map_buffer_range_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                    ctx->marks.h_mem, ctx->marks.va, MARKS_BYTES, 0,
                                    "free marks") != NV_OK) {
        marks_release(ctx, false);
        return false;
    }

    return true;
}

bool mc__mempool_mark_stream(mc_ctx_t *ctx, mc_stream_t *s) {
    if (s->mark != 0) {
        return true;
    }

    if (ctx->marks.va == 0 && !marks_make(ctx)) {
        return false;
    }

    if (ctx->marks.n_spare > 0) {
        s->mark = ctx->marks.spare[--ctx->marks.n_spare] + 1;
    } else if (ctx->marks.given < MARKS_SLOTS) {
        s->mark = ++ctx->marks.given;
    } else {
        MC_ERROR_LOG("stream-ordered memory: no free-marker slot left");
        return false;
    }

    return true;
}

void mc__mempool_mark_free(mc_ctx_t *ctx, mc_stream_t *s) {
    ctx->marks.count[s->mark - 1]++;
    s->mark_unsent = true;
}

uint32_t *mc__mempool_write_marks(mc_stream_t *s, const mc_channel_t *ch, uint32_t *pb) {
    const mc_ctx_t *ctx = s->ctx;
    uint32_t i = s->mark - 1;

    if (!s->mark_unsent) {
        return pb;
    }

    s->mark_unsent = false;
    return mc__write_sem_release(
        pb, ch->subchannel, ctx->marks.va + MARKS_TOP - i * sizeof(uint32_t), ctx->marks.count[i]);
}

void mc__mempool_marks_retire(mc_ctx_t *ctx, const mc_stream_t *s) {
    if (s->mark != 0) {
        ctx->marks.spare[ctx->marks.n_spare++] = s->mark - 1;
    }
}

void mc__mempool_marks_fini(mc_ctx_t *ctx) {
    if (ctx->marks.va != 0) {
        marks_release(ctx, true);
    }
}
