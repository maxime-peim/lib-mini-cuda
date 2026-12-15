/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * module/module.c — loading a cubin onto the device and launching its kernels.
 *
 * Parsing the cubin is module/cubin.c's job.  This file uploads the parsed code
 * into one device allocation, and on launch fills the kernel's constant bank 0
 * with the driver's dimensions and the caller's parameters, then queues the
 * launch on the stream's compute channel.
 *
 * The launch path builds bank 0 from the cubin's own image.  experimental/cbuf.c builds
 * the two-argument bank the experimental demos launch, which is a different
 * shape: a zeroed bank with the destination and token written at the offsets
 * the compiled SASS reads them from.
 */

#include "module/module.h"

#include "base/log.h"
#include "channel/submit.h"
#include "context/context.h"
#include "hal/arch.h"
#include "hal/launch.h"
#include "hal/methods.h"
#include "module/cubin.h"
#include "stream/stream.h"

#include <mc/mc.h>

#include <stdckdint.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The driver's values at the start of constant bank 0 (module/cubin.c). */
#define CB0_BLOCK_DIM 0x0
#define CB0_GRID_DIM 0xc

/* Instruction prefetch runs past a kernel's last instruction. */
#define CODE_PAD 1024u

#define MAX_GRID_X 0x7FFFFFFFu
#define MAX_GRID_YZ 0xFFFFu
#define MAX_BLOCK_XY 1024u
#define MAX_BLOCK_Z 64u
#define MAX_BLOCK_THREADS 1024u

struct mc_module {
    mc_ctx_t *ctx;
    void *code; /* a MC_VAS_UVM device allocation holding every kernel's code */
    struct mc_cubin cubin;
    mc_module_t *next;
};

static void module_free(mc_module_t *m) {
    mc__cubin_free(&m->cubin);

    if (m->code != nullptr) {
        (void)mc_free(m->ctx, m->code);
    }

    free(m);
}

/* Copy every kernel's code into one device allocation. */
static mc_status_t upload_code(mc_module_t *m) {
    size_t total;
    uint8_t *staging = nullptr;
    mc_status_t rc;
    uint32_t i;

    if (ckd_add(&total, m->cubin.code_bytes, CODE_PAD)) {
        return MC_EINVAL;
    }

    rc = mc_malloc_device(m->ctx, total, &m->code);
    if (rc == MC_OK) {
        rc = mc_malloc_host(m->ctx, total, (void **)&staging);
    }

    if (rc != MC_OK) {
        (void)mc_free(m->ctx, staging);
        return rc;
    }

    memset(staging, 0, total);
    for (i = 0; i < m->cubin.nfunctions; i++) {
        const struct mc_function *f = &m->cubin.functions[i];

        memcpy(staging + f->code_offset, f->code, f->code_bytes);
    }

    rc = mc_memcpy(m->ctx, m->code, staging, total);
    (void)mc_free(m->ctx, staging);
    return rc;
}

mc_status_t mc_sm_version(const mc_ctx_t *ctx, int *out_sm_version) {
    MC_CTX_GUARD(ctx);
    if (out_sm_version == nullptr) {
        return MC_EINVAL;
    }

    *out_sm_version = 0;

    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    *out_sm_version = ctx->arch->sm.version;
    return MC_OK;
}

mc_status_t mc_module_load_data(mc_ctx_t *ctx, const void *image, size_t len,
                                mc_module_t **out_module) {
    MC_CTX_GUARD(ctx);
    mc_module_t *m;
    mc_status_t rc;
    uint32_t i;

    if (ctx == nullptr || image == nullptr || out_module == nullptr) {
        return MC_EINVAL;
    }

    *out_module = nullptr;
    if (!mc_feature_supported(ctx, MC_FEAT_KERNEL_LAUNCH)) {
        return MC_EUNSUPPORTED;
    }

    m = calloc(1, sizeof(*m));
    if (m == nullptr) {
        return MC_EALLOC;
    }

    m->ctx = ctx;
    rc = mc__cubin_parse(image, len, ctx->arch->sm.version, &m->cubin);
    if (rc == MC_OK) {
        for (i = 0; i < m->cubin.nfunctions; i++) {
            m->cubin.functions[i].module = m;
        }

        rc = upload_code(m);
    }

    if (rc != MC_OK) {
        module_free(m);
        return rc;
    }

    ctx->code_generation++;
    m->next = ctx->modules;
    ctx->modules = m;
    *out_module = m;
    return MC_OK;
}

mc_status_t mc_module_unload(mc_module_t *module) {
    mc_module_t **link;

    if (module == nullptr) {
        return MC_OK;
    }

    for (link = &module->ctx->modules; *link != module; link = &(*link)->next) {
        if (*link == nullptr) {
            return MC_EINVAL;
        }
    }

    /* mc_free of the code waits for queued work. */
    *link = module->next;
    module_free(module);
    return MC_OK;
}

void mc__modules_fini(mc_ctx_t *ctx) {
    while (ctx->modules != nullptr) {
        (void)mc_module_unload(ctx->modules);
    }
}

mc_status_t mc_module_get_function(mc_module_t *module, const char *name,
                                   mc_function_t **out_function) {
    uint32_t i;

    if (module == nullptr || name == nullptr || out_function == nullptr) {
        return MC_EINVAL;
    }

    for (i = 0; i < module->cubin.nfunctions; i++) {
        if (strcmp(module->cubin.functions[i].name, name) == 0) {
            *out_function = &module->cubin.functions[i];
            return MC_OK;
        }
    }

    return MC_EINVAL;
}

/* Fill a CB0 slot for a launch: the bank's image as the cubin ships it, the
 * driver's dimensions, then the parameters at the offsets the cubin records. */
static void fill_cb0(const mc_function_t *f, uint8_t *cb0, const uint32_t grid[3],
                     const uint32_t block[3], void **params) {
    uint32_t i;

    memcpy(cb0, f->cb0_image, f->cb0_bytes);
    memcpy(cb0 + CB0_BLOCK_DIM, block, 3 * sizeof(uint32_t));
    memcpy(cb0 + CB0_GRID_DIM, grid, 3 * sizeof(uint32_t));
    for (i = 0; i < f->nparams; i++) {
        memcpy(cb0 + f->param_base + f->params[i].offset, params[i], f->params[i].size);
    }
}

static bool dims_valid(const uint32_t grid[3], const uint32_t block[3]) {
    if (grid[0] == 0 || grid[0] > MAX_GRID_X || grid[1] == 0 || grid[1] > MAX_GRID_YZ ||
        grid[2] == 0 || grid[2] > MAX_GRID_YZ) {
        return false;
    }

    if (block[0] == 0 || block[0] > MAX_BLOCK_XY || block[1] == 0 || block[1] > MAX_BLOCK_XY ||
        block[2] == 0 || block[2] > MAX_BLOCK_Z) {
        return false;
    }

    return (uint64_t)block[0] * block[1] * block[2] <= MAX_BLOCK_THREADS;
}

/* The launch's block and shared memory, checked against the SM. */
static mc_status_t describe_block(const mc_function_t *f, const uint32_t block[3],
                                  uint32_t shared_bytes, struct mc_launch_desc *launch) {
    const struct mc_arch_sm *sm = &f->module->ctx->arch->sm;

    if (f->local_bytes != 0) {
        MC_WARN_LOG("mc_launch_kernel: %s needs %u bytes of local memory, not supported yet",
                    f->name, f->local_bytes);
        return MC_EUNSUPPORTED;
    }

    memcpy(launch->block, block, sizeof(launch->block));
    if (ckd_add(&launch->shared_bytes, f->static_shared, shared_bytes)) {
        return MC_EINVAL;
    }

    return mc__smem_config(sm, launch) ? MC_OK : MC_EINVAL;
}

mc_status_t mc_launch_kernel(mc_function_t *f, uint32_t grid_x, uint32_t grid_y, uint32_t grid_z,
                             uint32_t block_x, uint32_t block_y, uint32_t block_z,
                             uint32_t shared_bytes, mc_stream_t *stream, void **params) {
    const uint32_t grid[3] = {grid_x, grid_y, grid_z};
    const uint32_t block[3] = {block_x, block_y, block_z};
    mc_ctx_t *ctx;
    mc_stream_t *s;
    mc_channel_t *ch;
    struct mc_uvm_extras *ex;
    struct mc_launch_desc launch = {};
    uint8_t *qmd;
    uint8_t *cb0;
    uint32_t *pb;
    uint32_t payload;
    uint32_t slot;
    uint64_t code_va;
    mc_status_t rc;

    if (f == nullptr || (f->nparams > 0 && params == nullptr) || !dims_valid(grid, block)) {
        return MC_EINVAL;
    }

    rc = describe_block(f, block, shared_bytes, &launch);
    if (rc != MC_OK) {
        return rc;
    }

    rc = mc_gpu_va(f->module->ctx, f->module->code, 0, &code_va);
    if (rc != MC_OK) {
        return rc;
    }

    ctx = f->module->ctx;
    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr || s->ctx != ctx) {
        return MC_EINVAL;
    }

    rc = mc__stream_fault_status(s);
    if (rc != MC_OK) {
        return rc;
    }

    ch = mc__stream_compute(s);
    if (ch == nullptr) {
        return MC_EIOCTL;
    }

    ex = &ch->x.uvm;

    pb = mc__stream_begin(s, ch, &payload);
    if (pb == nullptr) {
        return mc__channel_fault_status(ch);
    }

    /* The submission's segment index picks its slots, so they free up when
     * its segment does. */
    slot = payload % MC_CHANNEL_SLOTS;
    qmd = ex->arena_cpu + slot * MC_ARENA_QMD_SLOT;
    cb0 = ex->arena_cpu + MC_CHANNEL_SLOTS * MC_ARENA_QMD_SLOT + slot * MC_ARENA_CB0_SLOT;
    fill_cb0(f, cb0, grid, block, params);

    launch.prog_gpu_va = code_va + f->code_offset;
    launch.register_count = f->registers;
    launch.barrier_count = f->barriers;
    launch.cb0_gpu_va = (uint64_t)(uintptr_t)cb0;
    launch.cb0_bytes =
        (f->cb0_bytes + ctx->arch->compute->cbuf_align - 1) & ~(ctx->arch->compute->cbuf_align - 1);
    memcpy(launch.grid, grid, sizeof(grid));
    ctx->arch->compute->build_qmd(qmd, &launch);

    if (!ex->setup_done) {
        pb = mc__compute_write_setup(ctx->arch, ctx->gpu->lmem_window, ctx->gpu->smem_window, pb);
        ex->setup_done = true;
    }

    if (ex->code_generation != ctx->code_generation) {
        pb = mc__compute_write_invalidate_code(ctx->arch, pb);
        ex->code_generation = ctx->code_generation;
    }

    /* CB0 slots are reused at the same VAs, so the constant cache must not
     * serve a previous launch's arguments. */
    pb = mc__compute_write_launch(ctx->arch, pb, (uint64_t)(uintptr_t)qmd, ch->sema_gpu_va, payload,
                                  true);
    return mc__channel_publish(ch, pb, ctx->vf_doorbell);
}
