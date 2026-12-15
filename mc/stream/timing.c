/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/timing.c — the timing block: 2 MiB of cached system memory in the VA
 * pool, as the free markers' block (stream/mempool_marks.c), split into 16-byte
 * slots.  An event owns one slot; its record releases a timestamp there
 * (stream/stream.c), and cuEventElapsedTime's subtraction reads two of them.
 *
 * libcuda, measured on an A2 (probes/stream/event, wait in libcuda-research):
 * a timed event's record writes a 16-byte NvGpuSemaphore-shaped report, the
 * GPU timer in nanoseconds at +8.  libmc writes the same 8 bytes with the host
 * release's timestamp bit (hal/methods.c), which the class header defines for
 * every class libmc drives; the layout is the NvGpuSemaphore's, from the
 * driver's nvgputypes.h, not decoded from libcuda's memory.
 *
 * shortcut: 4096 slots per context, at most 4096 events alive or waiting to
 * be destroyed.  libcuda's event slots are not measured; upgrade the block
 * when a program needs more.
 */

#include "stream/timing.h"

#include "base/log.h"
#include "channel/submit.h"
#include "driver/rm.h"
#include "driver/rm_memory.h"
#include "driver/uvm.h"
#include "gpu/vaspace.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define TIMING_BYTES (2ULL << 20)
#define TIMING_SLOT_BYTES 16u
#define TIMING_SLOTS 4096u
#define TIMING_WORDS (TIMING_SLOTS / 64u)

struct mc_timing {
    NvU64 va;
    NvHandle h_mem;
    NvP64 rm_map;
    /* Slot bits: held by a live event, or by a destroyed one whose records have
     * not all retired (orphan); orphan[] marks the second kind. */
    uint64_t used[TIMING_WORDS];
    uint64_t orphan[TIMING_WORDS];
    mc_point_t owner[TIMING_SLOTS][MC_EVENT_OLDER + 1];
    uint32_t n_owner[TIMING_SLOTS];
};

/* Whether every record in `pts` has retired (or has no channel). */
static bool all_retired(const mc_point_t *pts, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        if (pts[k].ch != nullptr && !mc__channel_retired(pts[k].ch, pts[k].payload)) {
            return false;
        }
    }

    return true;
}

static bool bit_get(const uint64_t *b, uint32_t i) {
    return (b[i / 64] >> (i % 64)) & 1u;
}

static void bit_set(uint64_t *b, uint32_t i, bool on) {
    if (on) {
        b[i / 64] |= 1ull << (i % 64);
    } else {
        b[i / 64] &= ~(1ull << (i % 64));
    }
}

/* Free the orphans whose records have all retired. */
static void reclaim(struct mc_timing *t) {
    for (uint32_t i = 0; i < TIMING_SLOTS; i++) {
        if (!bit_get(t->orphan, i)) {
            continue;
        }

        if (all_retired(t->owner[i], t->n_owner[i])) {
            bit_set(t->orphan, i, false);
            bit_set(t->used, i, false);
        }
    }
}

int mc__timing_init(mc_ctx_t *ctx) {
    void *va;

    if (ctx->timing != nullptr) {
        return 0;
    }

    va = mc__va_pool_reserve(TIMING_BYTES, "timing records");
    if (va == nullptr) {
        return -1;
    }

    ctx->timing = calloc(1, sizeof(*ctx->timing));
    if (ctx->timing == nullptr) {
        mc__va_pool_unmap(va, TIMING_BYTES);
        return -1;
    }

    if (mc__rm_alloc_sysmem_block_at(ctx->ctl_fd, ctx->h_client, ctx->h_device,
                                     (NvU64)(uintptr_t)va, TIMING_BYTES, false, &ctx->timing->h_mem,
                                     &ctx->timing->rm_map) != NV_OK) {
        free(ctx->timing);
        ctx->timing = nullptr;
        mc__va_pool_unmap(va, TIMING_BYTES);
        return -1;
    }

    ctx->timing->va = (NvU64)(uintptr_t)va;
    if (mc__uvm_map_buffer_range_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client, ctx->gpu_inst_uuid,
                                    ctx->timing->h_mem, ctx->timing->va, TIMING_BYTES, 0,
                                    "timing records") != NV_OK) {
        mc__rm_unmap_memory(ctx->ctl_fd, ctx->h_client, ctx->h_device, ctx->timing->h_mem,
                            ctx->timing->rm_map);
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, ctx->timing->h_mem,
                           "timing records");
        mc__va_pool_unmap(va, TIMING_BYTES);
        free(ctx->timing);
        ctx->timing = nullptr;
        return -1;
    }

    return 0;
}

uint64_t mc__timing_slot_alloc(mc_ctx_t *ctx) {
    struct mc_timing *t = ctx->timing;

    if (t == nullptr) {
        return 0;
    }

    reclaim(t);
    for (uint32_t i = 0; i < TIMING_SLOTS; i++) {
        if (!bit_get(t->used, i)) {
            bit_set(t->used, i, true);
            return t->va + (uint64_t)i * TIMING_SLOT_BYTES;
        }
    }

    return 0;
}

void mc__timing_slot_free(mc_ctx_t *ctx, uint64_t slot, const mc_point_t *pending, uint32_t n) {
    struct mc_timing *t = ctx->timing;
    uint32_t i;

    if (t == nullptr || slot == 0) {
        return;
    }

    i = (uint32_t)((slot - t->va) / TIMING_SLOT_BYTES);
    if (all_retired(pending, n)) {
        bit_set(t->used, i, false);
        return;
    }

    memcpy(t->owner[i], pending, n * sizeof(*pending));
    t->n_owner[i] = n;
    bit_set(t->orphan, i, true);
}

void mc__timing_attach_host(mc_ctx_t *ctx, void *base) {
    ctx->timing = calloc(1, sizeof(*ctx->timing));
    if (ctx->timing != nullptr) {
        ctx->timing->va = (uint64_t)(uintptr_t)base;
    }
}

void mc__timing_fini(mc_ctx_t *ctx) {
    struct mc_timing *t = ctx->timing;

    if (t == nullptr) {
        return;
    }

    if (t->h_mem == 0) {
        free(t);
        ctx->timing = nullptr;
        return;
    }

    mc__uvm_free_range(ctx->uvm_fd, t->va, "free timing records");
    mc__rm_unmap_memory(ctx->ctl_fd, ctx->h_client, ctx->h_device, t->h_mem, t->rm_map);
    mc__va_pool_unmap((void *)(uintptr_t)t->va, TIMING_BYTES);
    mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_device, t->h_mem, "free timing records");
    free(t);
    ctx->timing = nullptr;
}
