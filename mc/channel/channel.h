/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/channel.h — per-kind channel bring-up and teardown,
 * implemented by channel/channel.c and driven by context/context.c's
 * mc_init / mc_fini.
 *
 * A channel's `type` is the RM allocation shape that brings it up.  What it
 * is used for belongs to its owner, which holds it by name (channel/channel.c).
 *
 * The selected copy-engine type flows unchanged through the TSG, the
 * channel, and the CE object; RM cross-checks it at each step, so the
 * lce_engine_type argument threaded through these functions must be the
 * one mc__pick_non_grce_lce returned.
 */
#ifndef MC_CHANNEL_CHANNEL_H
#define MC_CHANNEL_CHANNEL_H

#include "base/limits.h"
#include "hal/arch.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <nvgputypes.h> /* NvNotification */
#include <nvstatus.h>

/* Channel kind — what kind of bring-up this channel uses, not what it is
 * used for: the sysmem carrier's host channel is also the SM author's victim,
 * while the FB carrier has a victim channel of its own. */
typedef enum {
    MC_CH_TYPE_UVM = 0,
    MC_CH_TYPE_DMA = 1,
    MC_CH_TYPE_COMPUTE = 2,
} mc_channel_type_t;

/* ── Per-channel-kind extras ─────────────────────────────────────────────
 * Each kind owns a small struct with the state unique to it; the
 * mc_channel_t below holds them in a discriminated union keyed on
 * `type`, so call sites read `ch->x.uvm.field`
 * with compiler-checked access.  A carrier compute channel has none: what
 * it runs belongs to the research paths (experimental/ext.h).  Fields are
 * flat, one-per-line.
 */
struct mc_uvm_extras {
    NvHandle h_gpfifo_userd_mem; /* 2 MiB vidmem: GPFIFO+USERD */
    void *gpfifo_userd_cpu;      /* BAR1 mmap of the above */
    bool registered;             /* UVM_REGISTER_CHANNEL succeeded */

    /* Compute channels only.  The launch arena holds a QMD and a CB0 per
     * pushbuffer segment, so a launch's slots are freed when its submission
     * retires, as its segment is (MC_ARENA_* below). */
    NvHandle h_arena_mem;
    uint8_t *arena_cpu;       /* == its GPU VA (Paper F1) */
    bool arena_mapped;        /* UVM-mapped, so unmap on close */
    bool setup_done;          /* mc__compute_write_setup emitted */
    unsigned code_generation; /* ctx->code_generation at the last launch */
};

/* The compute launch arena: MC_CHANNEL_SLOTS QMD slots, then as many CB0
 * slots.  A CB0 slot covers the largest driver area (0x210 on sm_90) plus
 * the 4 KiB CUDA allows for parameters. */
#define MC_ARENA_QMD_SLOT 512u
#define MC_ARENA_CB0_SLOT 8192u
#define MC_ARENA_SIZE (4ULL * 1024ULL * 1024ULL)

/* A research carrier channel's own state (experimental/carrier_channel.h). */
struct mc_carrier_extras;

/* The other-channel waits one submission can make: the stream's previous
 * channel, its owed frees (mc_stream_t.owed) and an event. */
#define MC_CHANNEL_MAX_DEPS 10

/* ── Uniform per-channel struct ──────────────────────────────────────────
 * Holds the GPFIFO/pushbuffer/USERD/sema plumbing every channel needs,
 * plus a kind tag and a discriminated union of kind-specific extras.
 */
typedef struct mc_channel {
    /* identity */
    /* The architecture this channel was brought up for.  Submission
     * primitives take only a channel, so the descriptor has to be reachable
     * from one; a channel belongs to exactly one architecture for its whole
     * life, so carrying it here rather than threading it through every call
     * is both cheaper and more honest. */
    const mc_arch_desc_t *arch;
    mc_channel_type_t type; /* discriminates `x` below; selects bring-up shape */
    NvU32 subchannel;       /* NVA06F_SUBCHANNEL_* */
    NvU32 engine_type;      /* NV2080_ENGINE_TYPE_* */

    /* RM handles (allocated only when the channel's init succeeds). */
    NvHandle h_tsg;
    NvHandle h_channel;
    NvHandle h_engine; /* h_ce or h_compute */
    NvHandle h_gpfifo_mem;
    NvHandle h_pb_mem;
    NvHandle h_sema_mem;
    NvHandle h_error_mem; /* the channel's hObjectError, see error_notifier */

    /* CPU pointers (BAR1 / sysmem mappings). */
    void *gpfifo_cpu; /* base of the gpfifo+userd alloc */
    /* CPU base of the USERD region.
     * Untyped on purpose: the USERD
     * struct is per channel class, so
     * only channel/submit.c names it.  Use
     * the mc_userd_* accessors. */
    void *userd_cpu;
    volatile uint32_t *gpfifo_ring;
    uint32_t *pb_cpu;
    volatile uint32_t *sema_ptr;
    /* RM writes a non-zero status here when the channel is torn down by a
     * robust-channel error, such as an MMU fault: the check UVM makes in
     * uvm_channel_get_status.  Without it a fault leaves the semaphore where
     * it was, and a wait cannot tell a dead channel from a slow one. */
    volatile NvNotification *error_notifier;

    /* GPU virtual addresses. */
    NvU64 gpfifo_gpu_va;
    NvU64 pb_gpu_va;
    NvU64 sema_gpu_va;

    /* Hot-loop state. */
    NvU32 gpfifo_entries; /* ring depth, a power of two */
    NvU32 work_submit_token;
    NvU32 gp_put;         /* mutated by submit */
    NvU32 sema_payload;   /* mutated by submit */

    /* The pushbuffer ring (channel/submit.c), as byte counts since the
     * channel opened, which only grow: where the next submission may start,
     * where the one begun and not yet published starts and how many bytes it
     * reserved, and where each queued submission starts, by payload modulo
     * MC_CHANNEL_SLOTS. */
    uint64_t pb_head;
    uint64_t pb_open;
    uint32_t pb_open_bytes;
    uint64_t pb_start[MC_CHANNEL_SLOTS];

    /* What each in-flight submission waits for on other channels, by payload
     * modulo MC_CHANNEL_SLOTS: a channel whose next submission waits on a
     * broken one never gets past it, and inherits its fault
     * (mc__channel_fault_status).  Every channel waited on is the pool's,
     * which lives as long as the context. */
    struct {
        const struct mc_channel *on;
        uint32_t payload;
    } deps[MC_CHANNEL_SLOTS][MC_CHANNEL_MAX_DEPS];

    uint8_t n_deps[MC_CHANNEL_SLOTS];

    /* Kind-specific extras: the UVM channels' (every channel the stable
     * paths open). */
    union {
        struct mc_uvm_extras uvm;
    } x;

    /* A research carrier channel's own state, owned by
     * experimental/carrier_channel.c; null for every other channel. */
    struct mc_carrier_extras *carrier;
} mc_channel_t;

/* The handles every channel owns, freed in reverse allocation order: the
 * engine object, the channel, its TSG and the error notifier.  Each shape
 * frees its own buffers after these. */
void mc__channel_free_handles(mc_ctx_t *ctx, mc_channel_t *ch);

/* The channel's engine object: the compute class for a compute channel, the
 * copy engine class otherwise, bound to the channel's own engine type. */
NV_STATUS mc__channel_alloc_engine(mc_ctx_t *ctx, mc_channel_t *ch, bool compute);

/* Pieces of a UVM channel's bring-up, for the context's channel pool
 * (channel/pool.c).  mc__channel_open_notifier makes `ch`'s error notifier,
 * mc__channel_fetch_token reads its work-submit token, and
 * mc__channel_open_arena gives a compute channel its launch arena, which
 * mc__channel_close_arena frees once the channel is drained. */
int mc__channel_open_notifier(mc_ctx_t *ctx, mc_channel_t *ch);
NV_STATUS mc__channel_fetch_token(mc_ctx_t *ctx, mc_channel_t *ch);
int mc__channel_open_arena(mc_ctx_t *ctx, mc_channel_t *ch);
void mc__channel_close_arena(mc_ctx_t *ctx, mc_channel_t *ch);

#endif /* MC_CHANNEL_CHANNEL_H */
