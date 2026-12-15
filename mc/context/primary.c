/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * context/primary.c — each device's primary context, libcuda's
 * cuDevicePrimaryCtx* (mc/include/mc/mc_device.h).
 *
 * One reference-counted context per device, shared by every caller in the
 * process.  The first retain builds it, the last release tears it down, and a
 * reset tears it down while keeping the count.  Only those three reach the
 * driver; the count, the flags and the state live here, as libcuda keeps them
 * (libcuda-research cards/init/cuDevicePrimaryCtx.md).
 *
 * The context's struct is made once per device and never freed: a teardown
 * empties it and marks it destroyed, and the next retain builds into it again.
 * So the context handle a caller holds stays valid across a reset, work through it is
 * MC_ECONTEXT_DESTROYED until then, and the next retain returns the same
 * pointer, as libcuda's handle does (init/primary_reset).  The objects made in
 * the context do not survive: a teardown frees them as mc_fini does.  `destroyed`
 * is read without the lock, so a reset must not race other calls on the context.
 *
 * The primary context brings up what a libcuda program has: host copies, host
 * registration and kernel launch.  The research paths make their own context
 * with mc_init_ex.
 */
#include "context/context.h"
#include "gpu/device_table.h"

#include <mc/mc.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define PRIMARY_FEATURES (MC_FEATURES_BASIC | MC_FEAT_BIT(MC_FEAT_KERNEL_LAUNCH))

static struct {
    mc_ctx_t *ctx;  /* made by the first retain, never freed */
    int refs;
    unsigned flags; /* mc_device_primary_ctx_set_flags: kept and reported */
} g_primary[MC_MAX_DEVICES];

/* Held across a build or teardown, so a retain racing a release sees either
 * the whole context or none. */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

/* MC_EDEVICE for an ordinal that names no device, as libcuda's
 * CUDA_ERROR_INVALID_DEVICE; runs mc_driver_init if it has not run. */
static mc_status_t check_device(int dev) {
    int count = 0;
    mc_status_t st = mc_driver_init(0);

    if (st == MC_OK) {
        st = mc_device_get_count(&count);
    }

    if (st != MC_OK) {
        return st;
    }

    return (dev < 0 || dev >= count || dev >= MC_MAX_DEVICES) ? MC_EDEVICE : MC_OK;
}

static bool active(int dev) {
    return g_primary[dev].ctx != nullptr && !g_primary[dev].ctx->destroyed;
}

/* Empty a primary context's struct and mark it destroyed. */
static void empty(mc_ctx_t *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->primary = true;
    ctx->destroyed = true;
}

static void tear_down(int dev) {
    mc__ctx_teardown(g_primary[dev].ctx);
    empty(g_primary[dev].ctx);
}

mc_status_t mc_device_primary_ctx_retain(mc_ctx_t **out_ctx, int dev) {
    mc_status_t st;

    if (out_ctx == nullptr) {
        return MC_EINVAL;
    }

    *out_ctx = nullptr;
    st = check_device(dev);
    if (st != MC_OK) {
        return st;
    }

    pthread_mutex_lock(&g_lock);
    if (g_primary[dev].ctx == nullptr) {
        g_primary[dev].ctx = malloc(sizeof(mc_ctx_t));
        if (g_primary[dev].ctx == nullptr) {
            pthread_mutex_unlock(&g_lock);
            return MC_EALLOC;
        }

        empty(g_primary[dev].ctx);
    }

    if (!active(dev)) {
        mc_ctx_t *ctx = g_primary[dev].ctx;

        memset(ctx, 0, sizeof(*ctx));
        st = mc__ctx_build(ctx, dev, PRIMARY_FEATURES);
        if (st != MC_OK) {
            empty(ctx);
            pthread_mutex_unlock(&g_lock);
            return st;
        }

        ctx->primary = true;
    }

    g_primary[dev].refs++;
    *out_ctx = g_primary[dev].ctx;
    pthread_mutex_unlock(&g_lock);
    return MC_OK;
}

mc_status_t mc_device_primary_ctx_release(int dev) {
    mc_status_t st = check_device(dev);

    if (st != MC_OK) {
        return st;
    }

    pthread_mutex_lock(&g_lock);
    /* A teardown would join the worker this function runs on (stream/hostfn.c). */
    if (mc__ctx_on_worker(g_primary[dev].ctx)) {
        pthread_mutex_unlock(&g_lock);
        return MC_ENOT_PERMITTED;
    }

    if (g_primary[dev].refs == 0) {
        pthread_mutex_unlock(&g_lock);
        return MC_ECONTEXT;
    }

    if (--g_primary[dev].refs == 0 && active(dev)) {
        tear_down(dev);
    }

    pthread_mutex_unlock(&g_lock);
    return MC_OK;
}

mc_status_t mc_device_primary_ctx_reset(int dev) {
    mc_status_t st = check_device(dev);

    if (st != MC_OK) {
        return st;
    }

    pthread_mutex_lock(&g_lock);
    if (mc__ctx_on_worker(g_primary[dev].ctx)) {
        pthread_mutex_unlock(&g_lock);
        return MC_ENOT_PERMITTED;
    }

    if (active(dev)) {
        tear_down(dev);
    }

    pthread_mutex_unlock(&g_lock);
    return MC_OK;
}

mc_status_t mc_device_primary_ctx_get_state(int dev, unsigned *flags, int *is_active) {
    mc_status_t st;

    if (flags == nullptr || is_active == nullptr) {
        return MC_EINVAL;
    }

    st = check_device(dev);
    if (st != MC_OK) {
        return st;
    }

    pthread_mutex_lock(&g_lock);
    *flags = g_primary[dev].flags;
    *is_active = active(dev) ? 1 : 0;
    pthread_mutex_unlock(&g_lock);
    return MC_OK;
}

mc_status_t mc_device_primary_ctx_set_flags(int dev, unsigned flags) {
    mc_status_t st = check_device(dev);

    if (st != MC_OK) {
        return st;
    }

    pthread_mutex_lock(&g_lock);
    g_primary[dev].flags = flags;
    pthread_mutex_unlock(&g_lock);
    return MC_OK;
}

mc_status_t mc__primary_fini(mc_ctx_t *ctx) {
    int dev;

    for (dev = 0; dev < MC_MAX_DEVICES; dev++) {
        if (g_primary[dev].ctx == ctx) {
            return mc_device_primary_ctx_release(dev);
        }
    }

    return MC_EINVAL;
}
