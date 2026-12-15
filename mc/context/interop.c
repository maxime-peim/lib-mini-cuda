/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * context/interop.c — borrowed views of a context's driver objects
 * (mc/include/mc/mc_interop.h).
 */
#include "context/context.h"

#include <mc/mc_interop.h>

#include <string.h>

static_assert(NV_UUID_LEN == 16, "mc_interop_gpu_uuid promises 16 bytes");

mc_status_t mc_interop_fd(const mc_ctx_t *ctx, mc_interop_fd_t which, int *out_fd) {
    MC_CTX_GUARD(ctx);
    if (out_fd == nullptr) {
        return MC_EINVAL;
    }

    *out_fd = -1;

    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    switch (which) {
    case MC_INTEROP_FD_CTL:
        *out_fd = ctx->ctl_fd;
        return MC_OK;
    case MC_INTEROP_FD_DEV:
        *out_fd = ctx->dev_fd;
        return MC_OK;
    case MC_INTEROP_FD_UVM:
        *out_fd = ctx->uvm_fd;
        return MC_OK;
    }

    return MC_EINVAL;
}

mc_status_t mc_interop_rm_handle(const mc_ctx_t *ctx, mc_interop_rm_t which, uint32_t *out_handle) {
    MC_CTX_GUARD(ctx);
    if (out_handle == nullptr) {
        return MC_EINVAL;
    }

    *out_handle = 0;

    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    switch (which) {
    case MC_INTEROP_RM_CLIENT:
        *out_handle = ctx->h_client;
        return MC_OK;
    case MC_INTEROP_RM_DEVICE:
        *out_handle = ctx->h_device;
        return MC_OK;
    case MC_INTEROP_RM_SUBDEVICE:
        *out_handle = ctx->h_subdevice;
        return MC_OK;
    }

    return MC_EINVAL;
}

mc_status_t mc_interop_rm_vaspace(const mc_ctx_t *ctx, uint32_t *out_handle) {
    MC_CTX_GUARD(ctx);
    if (out_handle == nullptr) {
        return MC_EINVAL;
    }

    *out_handle = 0;

    if (ctx == nullptr) {
        return MC_EINVAL;
    }

    *out_handle = ctx->gpu->h_vaspace;
    return MC_OK;
}

/* The GPU's UUID is UVM's: it is known only once UVM has the device open
 * (uvm_fd >= 0), so a context without UVM has none to lend. */
mc_status_t mc_interop_gpu_uuid(const mc_ctx_t *ctx, uint8_t out[16]) {
    MC_CTX_GUARD(ctx);
    if (ctx == nullptr || out == nullptr || ctx->uvm_fd < 0) {
        return MC_EINVAL;
    }

    memcpy(out, ctx->gpu_inst_uuid, NV_UUID_LEN);
    return MC_OK;
}
