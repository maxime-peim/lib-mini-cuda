/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * context/context.c — library lifecycle: mc_init and mc_fini.
 *
 * mc_init borrows the GPU's objects from mc_driver_init (which checks the
 * loaded RM version before allocating anything), opens its own device node,
 * reserves the Paper-F1 VA pool, selects a copy engine, and brings up its
 * VA spaces and channels.  mc_fini tears them down in dependency order,
 * draining each channel before releasing the mappings it uses, and hands the
 * GPU back.
 *
 * Cleanup is best-effort: one release failure must not strand the rest of
 * the object tree.
 */

#define _GNU_SOURCE
#include "context/context.h"

#include "base/log.h"
#include "channel/channel.h"
#include "channel/engine.h"
#include "channel/pool.h"
#include "channel/submit.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/acquire.h"
#include "gpu/feature.h"
#include "gpu/init.h"
#include "gpu/vaspace.h"
#include "hal/arch.h"
#include "hal/detect.h"
#include "memory/alloc.h"
#include "memory/block.h"
#include "memory/pool/mempool.h"
#include "memory/ptr_index.h"
#include "module/module.h"
#include "stream/hostfn.h"
#include "stream/mempool_marks.h"
#include "stream/prefetch.h"
#include "stream/stream.h"
#include "stream/timing.h"

#include <nvtypes.h>                   /* NvU32 / NvU64 / NvHandle */

#include <class/cl2080_notification.h> /* NV2080_ENGINE_TYPE_GR0 */

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* Log the channels mc_init brought up. */
static void log_init_summary(mc_ctx_t *ctx) {
    MC_DEBUG_LOG("mc_init ok: client=0x%x device=0x%x", ctx->h_client, ctx->h_device);
    for (int k = 0; ctx->pool != nullptr && k < ctx->pool->count; k++) {
        MC_DEBUG_LOG("mc_init: pool channel %d 0x%x token 0x%x", k, ctx->pool->ch[k].h_channel,
                     ctx->pool->ch[k].work_submit_token);
    }
}

/* Device 0's primary context, as a libcuda program's first runtime call
 * retains it (context/primary.c). */
mc_status_t mc_init(mc_ctx_t **out_ctx) {
    return mc_device_primary_ctx_retain(out_ctx, 0);
}

mc_status_t mc_init_ex(mc_ctx_t **out_ctx, const mc_init_params_t *params) {
    mc_ctx_t *ctx;
    mc_status_t st;

    if (out_ctx == nullptr) {
        return MC_EINVAL;
    }

    *out_ctx = nullptr;

    /* Which GPU: a CUDA ordinal, 0 for a zeroed params struct.  mc_driver_init
     * runs here if the caller has not run it. */
    if (params != nullptr && params->size != sizeof(mc_init_params_t)) {
        MC_ERROR_LOG("mc_init_ex: params size %zu, this libmc knows %zu", params->size,
                     sizeof(mc_init_params_t));
        return MC_EINVAL;
    }

    int ordinal = (params != nullptr) ? params->device : 0;
    if (ordinal < 0) {
        MC_ERROR_LOG("mc_init_ex: invalid device ordinal %d", ordinal);
        return MC_EINVAL;
    }

    ctx = calloc(1, sizeof(*ctx));
    if (ctx == nullptr) {
        MC_ERROR_LOG("calloc ctx");
        return MC_EALLOC;
    }

    st = mc__ctx_build(ctx, ordinal,
                       (params != nullptr && params->features != 0) ? params->features
                                                                    : MC_FEATURES_ALL);
    if (st != MC_OK) {
        free(ctx);
        return st;
    }

    /* The new context is current to the calling thread, as libcuda's cuCtxCreate makes it
     * (libcuda-research init/ctx_create, init/ctx_stack destroy_top). */
    st = mc_ctx_push_current(ctx);
    if (st != MC_OK) {
        mc__ctx_teardown(ctx);
        free(ctx);
        return st;
    }

    *out_ctx = ctx;
    return MC_OK;
}

mc_status_t mc__ctx_build(mc_ctx_t *ctx, int ordinal, uint64_t wanted) {
    const mc_gpu_t *gpu;
    NvU32 lce_engine_type;
    /* The status of a failure whose site does not know a better one. */
    mc_status_t fail_status = MC_EIOCTL;
    mc_status_t st;
    uint64_t available;
    void *window;

    st = mc__gpu_acquire(ordinal, &gpu);
    if (st != MC_OK) {
        return st;
    }

    ctx->gpu = gpu;
    ctx->ordinal = ordinal;
#if MC_ENABLE_EXPERIMENTAL
    ctx->ext_ops = &mc__ctx_ext;
#endif
    ctx->ctl_fd = gpu->ctl_fd;
    ctx->uvm_fd = gpu->uvm_fd;
    ctx->uvm_pageable = gpu->uvm_pageable;
    ctx->h_client = gpu->client;
    ctx->h_device = gpu->h_device;
    ctx->h_subdevice = gpu->h_subdevice;
    ctx->h_p2p = gpu->h_p2p;
    ctx->p2p_va_space_token = gpu->p2p_va_space_token;
    memcpy(ctx->gpu_inst_uuid, gpu->inst_uuid, sizeof(ctx->gpu_inst_uuid));
    ctx->device_index = ordinal;
    ctx->pci_domain = gpu->info->pci_domain;
    ctx->pci_bus = (NvU8)gpu->info->pci_bus;
    ctx->pci_slot = (NvU8)gpu->info->pci_device;
    ctx->fb_heap_size = gpu->info->total_mem;
    snprintf(ctx->dev_path, sizeof(ctx->dev_path), MC_DEVICE_DEV_PATH_FMT, gpu->info->minor);

    ctx->dev_fd = open(ctx->dev_path, O_RDWR | O_CLOEXEC);
    if (ctx->dev_fd < 0) {
        MC_ERROR_LOG("open %s: %s", ctx->dev_path, strerror(errno));
        goto fail;
    }

    if (mc__rm_register_client_fd(ctx->ctl_fd, ctx->dev_fd) != NV_OK) {
        goto fail;
    }

    /* Identify the GPU and select its backend.  This is the earliest point it
     * can run -- the architecture query is subdevice-scoped -- and it must run
     * before rm_alloc_usermode below, which is the first allocation that names
     * an architecture-specific class.
     *
     * Everything allocated above is architecture-invariant (NV01_ROOT,
     * NV01_DEVICE_0, NV20_SUBDEVICE_0), so a rejected chip unwinds through the
     * ordinary failure path having touched nothing chip-specific.  Note this
     * does mean detection runs after some RM objects exist, unlike the driver
     * version check, which still runs before /dev/nvidia0 is even opened. */
    if (mc__detect_arch(ctx->ctl_fd, ctx->h_client, ctx->h_device, ctx->h_subdevice, &ctx->arch) !=
        0) {
        fail_status = MC_EARCH;
        goto fail;
    }

    /* Reconcile what the caller asked for with what this GPU and build can
     * provide.  Requesting something unavailable is not an error -- a caller
     * that hands over MC_FEATURES_ALL wants "everything you have", not a
     * failure on the first thing you lack -- so the request is intersected and
     * the result queried afterwards with mc_feature_supported(). */
    available = mc__features_available(ctx->arch);
    ctx->features = available & mc__features_requested(wanted);
    mc__features_log(ctx->features, available);

    /* Engine selection: non-GRCE LCEs drive the TSGs / channels / CEs.  The
     * fixed channels share the first; streams spread over the rest. */
    ctx->lce_count = mc__list_copy_engines(ctx->ctl_fd, ctx->h_client, ctx->h_subdevice, ctx->lce,
                                           MC_MAX_COPY_ENGINES);
    if (ctx->lce_count == 0) {
        MC_ERROR_LOG("mc_init: no usable copy engine on this GPU");
        goto fail;
    }

    lce_engine_type = ctx->lce[0];

    /* The USERMODE aperture: a register window exposing the VF doorbell.
     *
     * Hopper can map it through either BAR0 or BAR1.  The BAR0 window is the
     * GPU's, made by mc_driver_init as libcuda's cuInit makes it; a context on
     * Hopper adds its own BAR1 window, the one a GPU-side agent can be given a
     * PTE for.  Ampere and Ada have no BAR1 form at all: AMPERE_USERMODE_A
     * takes no allocation parameters, so there is nothing to ask BAR1 for.
     *
     * The doorbell itself sits at the same offset inside whichever window
     * exists -- the window base and the register pick up the same
     * virtualRegPhysOffset -- so the host's submission path is identical
     * either way.  What the BAR1 window buys is the ability to install a
     * doorbell PTE, which is why its absence costs the GPU-issued doorbell
     * paths and not ordinary copies. */
    ctx->h_usermode_bar0 = gpu->h_usermode;
    ctx->usermode_bar0_cpu = gpu->usermode_cpu;

    if (ctx->arch->cap.usermode_bar1_capable) {
        ctx->h_usermode_bar1 = ctx->arch->ops->alloc_usermode(ctx->ctl_fd, ctx->arch, ctx->h_client,
                                                              ctx->h_subdevice, true);
        if (!ctx->h_usermode_bar1) {
            goto fail;
        }

        if (mc__rm_map_memory(ctx->ctl_fd, ctx->dev_path, ctx->h_client, ctx->h_subdevice,
                              ctx->h_usermode_bar1, 0, MC_USERMODE_SIZE, 0, &window) != NV_OK) {
            goto fail;
        }

        ctx->usermode_bar1_cpu = window;
    }

    /* Ring through whichever window this architecture actually has. */
    ctx->vf_doorbell =
        (volatile uint32_t *)((ctx->arch->cap.usermode_bar1_capable ? ctx->usermode_bar1_cpu
                                                                    : ctx->usermode_bar0_cpu) +
                              ctx->arch->lay.vf_doorbell_offset);

    /* The research paths' carrier VA spaces and doorbell PTEs. */
    if (ctx->ext_ops != nullptr && ctx->ext_ops->vaspaces_up(ctx) != 0) {
        goto fail;
    }

    /* libcuda's channel pool in the UVM VA space, and the default stream
     * over the pool. */
    if (mc__pool_init(ctx) != 0 || mc__streams_init(ctx) != 0) {
        goto fail;
    }

    mc__block_init(ctx);
    if (mc__prefetch_init(ctx) == nullptr) {
        MC_WARN_LOG("mc_init: no prefetch semaphore pool; the first prefetch will retry");
    }

    /* The research paths' channels: the carriers' copy and compute channels. */
    if (ctx->ext_ops != nullptr && ctx->ext_ops->channels_up(ctx, lce_engine_type) != 0) {
        goto fail;
    }

    log_init_summary(ctx);
    return MC_OK;

fail:
    mc__ctx_teardown(ctx);
    return fail_status;
}

/* The features this context brought up, as mc_init settled them. */
/* The context whose worker this thread is running a function of, set by the worker
 * around each function or callback. */
static thread_local const mc_ctx_t *worker_ctx;

bool mc__ctx_on_worker(const mc_ctx_t *ctx) {
    return ctx != nullptr && worker_ctx == ctx;
}

void mc__ctx_set_on_worker(const mc_ctx_t *ctx, bool on) {
    worker_ctx = on ? ctx : nullptr;
}

bool mc__ctx_on_any_worker(void) {
    return worker_ctx != nullptr;
}

mc_status_t mc__ctx_fault(const mc_ctx_t *ctx) {
    const mc_pool_t *pool = ctx->pool;

    for (int k = 0; pool != nullptr && k < pool->count; k++) {
        if (mc__channel_faulted(&pool->ch[k])) {
            return mc__channel_fault_status(&pool->ch[k]);
        }
    }

    return MC_OK;
}

bool mc_feature_supported(const mc_ctx_t *ctx, mc_feature_t f) {
    if (ctx == nullptr || (unsigned)f >= MC_FEAT_LIMIT) {
        return false;
    }

    return (ctx->features & MC_FEAT_BIT(f)) != 0;
}

/* A primary context is released, not destroyed (context/primary.c); any
 * other is torn down and freed. */
mc_status_t mc_fini(mc_ctx_t *ctx) {
    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    /* Joins the worker that runs this function, and waits for it (stream/hostfn.c). */
    if (mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    if (ctx->primary) {
        return mc__primary_fini(ctx);
    }

    mc__ctx_pop_if_current(ctx);
    mc__ctx_teardown(ctx);
    free(ctx);
    return MC_OK;
}

/*
 * mc__ctx_teardown takes the context down in dependency order.  Modules, the
 * prefetcher and the streams go first: module code is a UVM allocation, and
 * stream channels live in the UVM VA space.  Then the channels: the research
 * paths' (channels_down), and the pool last.  Each *_fini drains and disables
 * its channel before anything it maps goes.  Then the research paths' VA
 * spaces, the user allocations the caller did not free (reaped only
 * once every channel is disabled: unmapping under an active channel can
 * wedge the GPU, the Paper-F1 invariant), the pool and the device blocks,
 * the context's own BAR1 window and handle, its device fd, its reference on
 * the VA pool, and its reference on the GPU (mc__gpu_release).  The GPU's
 * objects are not freed here: they live until the process exits.
 *
 * Best-effort: every sub-step checks its own precondition, so the partial
 * state a failed mc__ctx_build leaves is safe to pass in (its fail path calls
 * it).
 */
void mc__ctx_teardown(mc_ctx_t *ctx) {
    int i;

    /* Modules, then streams: module code is a UVM allocation.  Prefetches last: a stream waits for
     * its own by reading its cell in the semaphore pool, which their teardown unmaps. */
    mc__hostfn_fini(ctx);
    mc__modules_fini(ctx);
    mc__streams_fini(ctx);
    mc__prefetch_fini(ctx);

    /* Channels: reverse-dependency order, the research paths' first (an SM
     * kernel may still be authoring submissions to a victim channel), then
     * the pool.  Each *_fini drains + disables its channel before unmapping
     * anything, so no GPU work survives. */
    if (ctx->ext_ops != nullptr) {
        ctx->ext_ops->channels_down(ctx);
    }

    mc__pool_fini(ctx);

    /* The research paths' carrier VA spaces, each with its own BAR1 doorbell
     * PTE.  All channel buffers were unmapped above.  The UVM VA space is the
     * GPU's. */
    if (ctx->ext_ops != nullptr) {
        ctx->ext_ops->vaspaces_down(ctx);
    }

    /* Reap the user allocations the caller left.  Every channel is disabled
     * by now, so the GPU cannot reference these PTEs; unmapping under an
     * active channel can wedge the GPU.  The VA spaces are already freed,
     * with every carrier mapping in them; the research paths reap their
     * carrier allocations here too. */
    for (i = 0; i < ctx->alloc_len; i++) {
        if (ctx->allocs[i].ptr != nullptr) {
            mc__alloc_release(ctx, &ctx->allocs[i], false);
        }
    }

    if (ctx->ext_ops != nullptr) {
        ctx->ext_ops->allocs_down(ctx);
    }

    /* The pool's chunks, then the device blocks and their windows.  Device
     * blocks unregister from the GPU's P2P object as they go; that object is
     * the GPU's, so it is not freed here. */
    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    mc__timing_fini(ctx);
    mc__block_fini(ctx);

    /* The context's own BAR1 window; the BAR0 one is the GPU's. */
    if (ctx->usermode_bar1_cpu) {
        mc__va_pool_unmap((void *)ctx->usermode_bar1_cpu, MC_USERMODE_SIZE);
    }

    if (ctx->h_usermode_bar1) {
        mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_subdevice, ctx->h_usermode_bar1,
                           "h_usermode_bar1");
    }

    if (ctx->dev_fd >= 0) {
        close(ctx->dev_fd);
    }

    mc__gpu_release(ctx->gpu);

    if (ctx->ext_ops != nullptr) {
        ctx->ext_ops->fini(ctx);
    }

    mc__ptr_index_drop(ctx);
    free(ctx->allocs);
}
