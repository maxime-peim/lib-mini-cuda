/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * context/context.h — mc_ctx_t, the library's private context.  Its layout
 * names the subsystem types: channels (channel.h), the allocation table
 * (alloc.h), and streams and events (stream.h).  The shared
 * sizes are in limits.h.  Kept separate from the public <mc/mc.h> so mc_ctx_t
 * stays opaque to users (they hold a mc_ctx_t * only: no sizeof, no stack
 * allocation, no field access).
 */
#ifndef MC_CONTEXT_CONTEXT_H
#define MC_CONTEXT_CONTEXT_H

#include "base/limits.h"
#include "driver/devnode.h"
#include "gpu/gpu.h"
#include "gpu/process.h"
#include "hal/arch.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <nvCpuUuid.h>  /* NV_UUID_LEN */
#include <nvgputypes.h> /* NvNotification */

#include <stdint.h>

/* Device-block windows and blocks, defined in memory/block.h; the context
 * holds only arrays of them. */
typedef struct mc_window mc_window_t;
typedef struct mc_block mc_block_t;

typedef struct mc_prefetcher mc_prefetcher_t;

/* What the research paths built into the library add to a context
 * (mc/experimental/, compiled when MC_ENABLE_EXPERIMENTAL).  The context calls
 * them and never names their code, so the library builds without them.
 *
 *   vaspaces_up    mc_init, once the usermode windows are mapped: their state
 *                  and VA spaces.  Returns 0, or -1 to fail mc_init.
 *   channels_up    mc_init, once the pool and the streams are up: their
 *                  channels.  `lce_engine_type` is the copy engine the context's
 *                  own channels use.  Returns 0, or -1 to fail mc_init.
 *   channels_down  mc_fini, before the pool goes.
 *   vaspaces_down  mc_fini, once every channel is gone.
 *   allocs_down    mc_fini, where the context reaps its own allocations: every
 *                  channel disabled and the VA spaces gone.
 *   fini           mc_fini, after the channels and VA spaces are gone.
 * mc_fini calls every *_down and fini on a context mc_init failed to build,
 * too.
 *   wait_idle      the context-wide wait (mc__ctx_wait_idle): wait for their
 *                  host-authored copy channels.  A channel RM tore down is not
 *                  waited for, as the context's own are not.
 *
 * Their state is mc_ctx_t.ext, defined by experimental/ext.h. */
typedef struct mc_ctx_ext {
    int (*vaspaces_up)(mc_ctx_t *ctx);
    int (*channels_up)(mc_ctx_t *ctx, NvU32 lce_engine_type);
    void (*channels_down)(mc_ctx_t *ctx);
    void (*vaspaces_down)(mc_ctx_t *ctx);
    void (*allocs_down)(mc_ctx_t *ctx);
    void (*fini)(mc_ctx_t *ctx);
    mc_status_t (*wait_idle)(mc_ctx_t *ctx);
} mc_ctx_ext_t;

/* The research paths' hooks, defined by experimental/ext.c in a build that has
 * them; mc_init sets mc_ctx_t.ext_ops to it there and leaves it null otherwise. */
extern const mc_ctx_ext_t mc__ctx_ext;

/* The levels above the context own these; it holds only pointers to them, so
 * this header stays below memory/, channel/ and stream/ (cmake/includes.cmake). */
typedef struct mc_alloc mc_alloc_t;

/* ── Library context ──────────────────────────────────────────────────────
 * All the state that survives across API calls.  Each channel is held by
 * its owner: the pool, a stream, or the research paths' ext.
 */
struct mc_ctx {
    /* Set once by mc__detect_arch in mc_init; constant after.  Every class id,
     * layout offset and capability bit is read through here rather than baked
     * into a call site. */
    const mc_arch_desc_t *arch;

    /* Features actually brought up: what the architecture and build can
     * provide, intersected with what the caller requested.  Queried through
     * mc_feature_supported(); channels and VA spaces for anything not in
     * here were never created. */
    uint64_t features;

    /* The research paths' hooks, or nullptr in a build without them, and
     * their state, which only they read. */
    const mc_ctx_ext_t *ext_ops;
    struct mc_ext *ext;

    /* ---- Borrowed from mc_driver_init (ctx->gpu): copies of its fields, never
     * freed here.  The GPU's objects outlive every context. ---- */

    /* The GPU record the borrowed fields below copy, as mc__gpu_acquire hands
     * it out, and the CUDA ordinal it was acquired under. */
    const mc_gpu_t *gpu;
    int ordinal;
    int ctl_fd;           /* borrowed: the control node, never closed here */
    int uvm_fd;           /* borrowed: the UVM fd, never closed here */
    bool uvm_pageable;    /* UVM_PAGEABLE_MEM_ACCESS: GPUs reach pageable memory */
    NvHandle h_client;    /* borrowed: the RM root client */
    NvHandle h_device;    /* borrowed */
    NvHandle h_subdevice; /* borrowed */

    /* NV50_THIRD_PARTY_P2P under h_subdevice, or 0 when the driver refused it,
     * and the token RM gave the UVM VA space when it was registered with it. */
    NvHandle h_p2p;           /* borrowed */
    NvU64 p2p_va_space_token; /* borrowed */

    /* GPU UUID for UVM calls: borrowed. */
    NvU8 gpu_inst_uuid[NV_UUID_LEN];

    /* The BAR0 usermode window is the GPU's: borrowed from mc_driver_init, its
     * mapping included. */
    NvHandle h_usermode_bar0;
    volatile uint8_t *usermode_bar0_cpu;

    /* ---- Owned by this context: released in mc_fini. ---- */

    /* The context's own /dev/nvidia<minor>, registered with ctl_fd; closed in
     * mc_fini. */
    int dev_fd;

    /* The BAR1 usermode window, allocated and mapped by this context; freed and
     * unmapped in mc_fini. */
    NvHandle h_usermode_bar1;
    volatile uint8_t *usermode_bar1_cpu;

    /* The doorbell register, inside whichever usermode window the architecture
     * has.  It points into a mapping owned above and is not freed on its own. */
    volatile uint32_t *vf_doorbell;

    /* ---- The device this context drives. ---- */

    /* The GPU this context drives, as selected at mc_init_ex time.
     * device_index is its CUDA ordinal; dev_path is its "/dev/nvidia<minor>"
     * node path, opened fresh wherever RM needs a device fd
     * (the main dev_fd above, plus the per-allocation and per-mapping fds
     * rm.c opens).  The control node is shared and stays MC_CONTROL_DEV_PATH. */
    int device_index;
    char dev_path[MC_DEV_PATH_MAX];

    /* The card's PCI address, from CARD_INFO at init.  It names the card's
     * dmem cgroup region, which bounds what mc_mem_get_info reports. */
    NvU32 pci_domain;
    NvU8 pci_bus;
    NvU8 pci_slot;

    /* MEMACCT_GET_IMPL was asked; libcuda asks it on the first memory query. */
    bool memacct_asked;

    /* Device and host blocks and the windows they are carved from (block.c). */
    mc_window_t *windows;
    int window_len;
    int window_cap;
    mc_block_t *blocks;
    int block_len;
    int block_cap;

    /* Allocation table for mc_malloc / mc_free tracking: alloc_len slots of
     * which alloc_cap are allocated, grown by mc__alloc_table_insert.  A slot
     * with ptr == nullptr is free. */
    mc_alloc_t *allocs;
    int alloc_len;
    int alloc_cap;

    /* Copy engines a channel may run on (non-GRCE, sysmem-capable), in
     * mc__list_copy_engines order: the pool has a copy TSG on each. */
    NvU32 lce[MC_MAX_COPY_ENGINES];
    int lce_count;

    /* libcuda's channel pool (channel/pool.h), made with the context. */
    struct mc_pool *pool;

    /* The NULL stream, on the pool's first graphics and copy channels. */
    struct mc_stream *default_stream;

    /* Unique in the process, from a counter that never repeats: keys the per-thread
     * streams a thread keeps for this context (stream/stream.c). */
    uint64_t serial;

    /* Live streams, newest first; mc_fini destroys any left. */
    mc_stream_t *streams;

    /* Loaded modules; mc_fini unloads any left.  code_generation counts
     * loads, so a compute channel knows to drop its instruction cache when
     * code may have moved into VAs it fetched from before. */
    struct mc_module *modules;
    unsigned code_generation;
    /* libmc's copy kernels (stream/memcpy.c), loaded at the first
     * device-to-device copy: mc_copy_1, mc_copy_4 and mc_copy_16, in that
     * order.  The module is in `modules`, so mc_fini unloads it.  A failed
     * load is not retried: the copy engine runs those copies from then on. */
    struct mc_module *copy_module;
    struct mc_function *copy_fn[3];
    bool copy_load_failed;

    /* The semaphore pool and worker thread of mc_mem_prefetch, made on the
     * first prefetch (stream/prefetch.c). */
    struct mc_prefetcher *prefetcher;

    /* The worker thread of mc_launch_host_func and mc_stream_add_callback, made on the
     * first launch (stream/hostfn.c). */
    struct mc_hostfn *hostfn;

    /* Stream-ordered pools (memory/pool/mempool.c): the device's pool, made on first
     * use; the created and imported pools; the one mc_malloc_async takes from,
     * null for the device's; the address space their ranges are packed into;
     * and the device's memory and RM's id for it, asked once. */
    struct mc_mem_pool *mempool;
    struct mc_mem_pool *mempools;
    struct mc_mem_pool *mempool_current;
    struct mc_mempool_reservation *mempool_reservations;
    NvU64 fb_heap_size;
    NvU32 gpu_id;

    /* The free markers (stream/mempool_marks.c): cached sysmem in the VA pool, made on
     * the first stream-ordered allocation or free, as libcuda's.  Each stream
     * that allocates or frees gets a 32-bit slot; its GPU work releases there
     * how many of its frees it has passed.  count[] keeps each slot's count
     * across the streams that hold it; spare[] holds the slots of destroyed
     * streams, the last given back first.  va == 0 until the block is made. */
    struct {
        NvU64 va;
        NvHandle h_mem;
        NvP64 rm_map;
        uint32_t given;
        uint32_t n_spare;
        uint32_t *count;
        uint32_t *spare;
    } marks;

    /* The timing records of events (stream/timing.c): cached sysmem in the VA pool,
     * made at the first timed event.  NULL until then, or when it could not be made. */
    struct mc_timing *timing;

    /* A device's primary context (context/primary.c) rather than one
     * mc_init_ex made, and whether a reset or its last release tore it down.
     * A primary context's struct outlives its teardowns, so a held pointer
     * stays valid and the next retain rebuilds into it, as libcuda's handle
     * survives cuDevicePrimaryCtxReset (libcuda-research init/primary_reset). */
    bool primary;
    bool destroyed;
};

/* MC_OK until a GPU fault has ended work on one of the context's pool
 * channels, then that fault's status (mc__channel_fault_status), the first
 * channel's in pool order.  Streams share the pool's channels, so a fault is
 * the whole context's, as libcuda's is (libcuda-research module/fault). */
mc_status_t mc__ctx_fault(const mc_ctx_t *ctx);

/* Whether the calling thread is `ctx`'s host-function worker, running a function or a
 * callback of it (stream/hostfn.c).  libcuda refuses context calls from there.  Keyed to
 * the context: a function of one context may use another.  `on` sets or clears it. */
bool mc__ctx_on_worker(const mc_ctx_t *ctx);
void mc__ctx_set_on_worker(const mc_ctx_t *ctx, bool on);

/* Whether the calling thread runs a function or callback of any context (context.c). */
bool mc__ctx_on_any_worker(void);

/* Pops `ctx` when it tops the calling thread's current-context stack (context/current.c). */
void mc__ctx_pop_if_current(const mc_ctx_t *ctx);

/* Work through a torn-down primary context is MC_ECONTEXT_DESTROYED, as
 * libcuda's cuMemAlloc through a reset handle (init/primary_reset), and
 * through a faulted one is the fault, which every later call returns as
 * libcuda's do: measured for a query, an allocation, a stream's creation, a
 * copy, a synchronize and a free (module/fault), assumed for the rest.  A null
 * context is left to the caller's own rule.  Every public entry that takes a
 * context runs this first; mc_fini does not, so a faulted context can be
 * released. */
/* An entry point's first check, before its arguments: the process must be
 * between mc_driver_init and exit (mc__process_state). */
#define MC_PROCESS_GUARD()                                                                         \
    do {                                                                                           \
        mc_status_t mc_state_ = mc__process_state();                                               \
                                                                                                   \
        if (mc_state_ != MC_OK) {                                                                  \
            return mc_state_;                                                                      \
        }                                                                                          \
    } while (0)

#define MC_CTX_GUARD(ctx)                                                                          \
    do {                                                                                           \
        MC_PROCESS_GUARD();                                                                        \
        if ((ctx) != nullptr && (ctx)->destroyed) {                                                \
            return MC_ECONTEXT_DESTROYED;                                                          \
        }                                                                                          \
                                                                                                   \
        if ((ctx) != nullptr) {                                                                    \
            mc_status_t mc_fault_ = mc__ctx_fault(ctx);                                            \
                                                                                                   \
            if (mc_fault_ != MC_OK) {                                                              \
                return mc_fault_;                                                                  \
            }                                                                                      \
        }                                                                                          \
    } while (0)

/* MC_CTX_GUARD for a memory function that needs a context: a NULL one is libcuda's "no current
 * context", CUDA_ERROR_INVALID_CONTEXT (memory/mem_states, no_ctx).  It is checked before the
 * arguments; with both wrong libcuda was not measured. */
#define MC_CTX_REQUIRED(ctx)                                                                       \
    do {                                                                                           \
        MC_CTX_GUARD(ctx);                                                                         \
        if ((ctx) == nullptr) {                                                                    \
            return MC_ECONTEXT;                                                                    \
        }                                                                                          \
    } while (0)

/* Build a context into `ctx`, zeroed by the caller, on the GPU at `ordinal`
 * with the features in `wanted` that the GPU and build provide.  On failure
 * everything built is torn down and the status returned; `ctx` is the
 * caller's to free or reuse. */
mc_status_t mc__ctx_build(mc_ctx_t *ctx, int ordinal, uint64_t wanted);

/* Tear down what mc__ctx_build made, leaving the struct itself (mc_fini's
 * teardown, without the free).  Safe on a partly built context. */
void mc__ctx_teardown(mc_ctx_t *ctx);

/* mc_fini of a primary context: release the reference it stands for. */
mc_status_t mc__primary_fini(mc_ctx_t *ctx);

#endif /* MC_CONTEXT_CONTEXT_H */
