/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * parity_mc.h — what a libmc twin needs besides parity.h.
 *
 * libmc numbers its statuses as CUresult does: MC_OK is 0, MC_EINVAL 1,
 * MC_EALLOC 2, MC_ENOT_INITIALIZED 3, MC_EDEINITIALIZED 4, MC_EDEVICE 101, MC_ECONTEXT 201,
 * MC_EHANDLE 400, MC_EILLEGAL_STATE 401, MC_ENOTFOUND 500, MC_ENOTREADY 600,
 * MC_EILLEGAL_ADDRESS 700, MC_ECONTEXT_DESTROYED 709, MC_EHOST_MEMORY_ALREADY_REGISTERED 712,
 * MC_EHOST_MEMORY_NOT_REGISTERED 713, MC_ELAUNCH_FAILED 719, MC_ENOT_PERMITTED 800,
 * MC_EUNSUPPORTED 801, MC_EINTERNAL 999.
 * Equal numbers mean the names match by value, so the switch below maps each status to the CUDA
 * name of the same value.  The libmc-only statuses (MC_ETIMEOUT and up, 1000 or more) have no CUDA
 * name and print their own, which never equals a libcuda result.
 */

#ifndef MC_PARITY_MC_H
#define MC_PARITY_MC_H

#include <mc/mc.h>

#include <stddef.h>
#include <stdio.h>

/* The features a libcuda program has: copies, host registration and kernel
 * launch.  A twin's context asks for these alone, so the carriers and channels
 * the research paths add, which libcuda never creates, stay out of its trace. */
#define PARITY_MC_FEATURES (MC_FEATURES_BASIC | MC_FEAT_BIT(MC_FEAT_KERNEL_LAUNCH))

/* mc_init with PARITY_MC_FEATURES: the context a libcuda program would get. */
static inline mc_status_t parity_mc_init(mc_ctx_t **ctx) {
    mc_init_params_t params = {.size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES};

    return mc_init_ex(ctx, &params);
}

static inline const char *parity_mc_status(mc_status_t rc) {
    switch (rc) {
    case MC_OK:
        return "CUDA_SUCCESS";
    case MC_EINVAL:
        return "CUDA_ERROR_INVALID_VALUE";
    case MC_EALLOC:
        return "CUDA_ERROR_OUT_OF_MEMORY";
    case MC_ENOT_INITIALIZED:
        return "CUDA_ERROR_NOT_INITIALIZED";
    case MC_EDEINITIALIZED:
        return "CUDA_ERROR_DEINITIALIZED";
    case MC_EDEVICE:
        return "CUDA_ERROR_INVALID_DEVICE";
    case MC_ECONTEXT:
        return "CUDA_ERROR_INVALID_CONTEXT";
    case MC_EHANDLE:
        return "CUDA_ERROR_INVALID_HANDLE";
    case MC_EILLEGAL_STATE:
        return "CUDA_ERROR_ILLEGAL_STATE";
    case MC_ENOTFOUND:
        return "CUDA_ERROR_NOT_FOUND";
    case MC_ENOTREADY:
        return "CUDA_ERROR_NOT_READY";
    case MC_EILLEGAL_ADDRESS:
        return "CUDA_ERROR_ILLEGAL_ADDRESS";
    case MC_ECONTEXT_DESTROYED:
        return "CUDA_ERROR_CONTEXT_IS_DESTROYED";
    case MC_ELAUNCH_FAILED:
        return "CUDA_ERROR_LAUNCH_FAILED";
    case MC_EUNSUPPORTED:
        return "CUDA_ERROR_NOT_SUPPORTED";
    case MC_ENOT_PERMITTED:
        return "CUDA_ERROR_NOT_PERMITTED";
    case MC_EHOST_MEMORY_ALREADY_REGISTERED:
        return "CUDA_ERROR_HOST_MEMORY_ALREADY_REGISTERED";
    case MC_EHOST_MEMORY_NOT_REGISTERED:
        return "CUDA_ERROR_HOST_MEMORY_NOT_REGISTERED";
    case MC_EINTERNAL:
        return "CUDA_ERROR_UNKNOWN";
    case MC_EIOCTL:
        return "MC_EIOCTL";
    case MC_EVERSION:
        return "MC_EVERSION";
    case MC_EARCH:
        return "MC_EARCH";
    default:
        return mc_status_name(rc);
    }
}

/* One SM's cubin of a twin kernel: the generated <name>_cubins.h holds one
 * per architecture the build enables (tools/embed_cubins.py), where
 * libcuda-research's probe embeds one image, rebuilt per board. */
typedef struct {
    int sm; /* as mc_sm_version reports it; 0 ends a table */
    const unsigned char *bytes;
    size_t len;
} parity_cubin_t;

/* The entry of `all` for this context's SM, or the terminator (no bytes),
 * which mc_module_load_data refuses. */
static inline const parity_cubin_t *parity_cubin(const mc_ctx_t *ctx, const parity_cubin_t *all) {
    int sm = 0;

    (void)mc_sm_version(ctx, &sm);
    while (all->sm != 0 && all->sm != sm) {
        all++;
    }

    return all;
}

/* Its bytes, saying so when this build has none for the GPU. */
static inline const unsigned char *parity_cubin_bytes(const mc_ctx_t *ctx,
                                                      const parity_cubin_t *all) {
    const parity_cubin_t *c = parity_cubin(ctx, all);

    if (c->sm == 0) {
        fprintf(stderr, "parity: no cubin for this GPU's SM in this build (MC_ARCHS)\n");
    }

    return c->bytes;
}

/* The bytes and length of kernel `name` for this context's GPU, as
 * mc_module_load_data takes them. */
#define PARITY_CUBIN(ctx, name)                                                                    \
    parity_cubin_bytes((ctx), name##_cubins), parity_cubin((ctx), name##_cubins)->len

#endif /* MC_PARITY_MC_H */
