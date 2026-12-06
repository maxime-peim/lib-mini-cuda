/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * core/interop.c — borrowed views of a context's driver objects
 * (mc/include/mc/mc_interop.h).
 */
#include "internal/types.h"

#include <mc/mc_interop.h>

#include <string.h>

static_assert(NV_UUID_LEN == 16, "mc_interop_gpu_uuid promises 16 bytes");

MC_API int mc_interop_fd(const mc_ctx_t *ctx, mc_interop_fd_t which) {
    if (ctx == nullptr)
        return -1;
    switch (which) {
    case MC_INTEROP_FD_CTL:
        return ctx->ctl_fd;
    case MC_INTEROP_FD_DEV:
        return ctx->dev_fd;
    case MC_INTEROP_FD_UVM:
        return ctx->uvm_fd;
    }

    return -1;
}

MC_API uint32_t mc_interop_rm_handle(const mc_ctx_t *ctx, mc_interop_rm_t which) {
    if (ctx == nullptr)
        return 0;
    switch (which) {
    case MC_INTEROP_RM_CLIENT:
        return ctx->h_client;
    case MC_INTEROP_RM_DEVICE:
        return ctx->h_device;
    case MC_INTEROP_RM_SUBDEVICE:
        return ctx->h_subdevice;
    }

    return 0;
}

MC_API uint32_t mc_interop_rm_vaspace(const mc_ctx_t *ctx, mc_vas_t vas) {
    if (ctx == nullptr || (unsigned)vas >= MC_VAS_COUNT)
        return 0;
    return ctx->vas[vas].h_vaspace;
}

MC_API mc_status_t mc_interop_gpu_uuid(const mc_ctx_t *ctx, uint8_t out[16]) {
    if (ctx == nullptr || out == nullptr || ctx->uvm_fd < 0)
        return MC_EINVAL;
    memcpy(out, ctx->gpu_inst_uuid, NV_UUID_LEN);
    return MC_OK;
}
