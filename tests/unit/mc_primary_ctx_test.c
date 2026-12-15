/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_primary_ctx_test — the primary contexts' bookkeeping against what
 * libcuda does (libcuda-research init/device_query, init/primary_reset):
 * the first retain builds and later ones share, the last release tears down,
 * a reset tears down and keeps the count and the handle, the next retain
 * rebuilds into the same handle, and the flags are kept.  No GPU: only
 * context/primary.c is linked, and the build, teardown and device count it
 * calls are counters here.
 */

#include "context/context.h"

#include <mc/mc.h>

#include <stdio.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static int builds;
static int teardowns;
static uint64_t built_features;
static mc_status_t build_status = MC_OK;

mc_status_t mc_driver_init(unsigned flags) {
    (void)flags;
    return MC_OK;
}

mc_status_t mc_device_get_count(int *count) {
    *count = 2;
    return MC_OK;
}

mc_status_t mc__ctx_build(mc_ctx_t *ctx, int ordinal, uint64_t wanted) {
    (void)ordinal;
    builds++;
    if (build_status != MC_OK) {
        return build_status;
    }

    built_features = wanted;
    ctx->features = wanted;
    return MC_OK;
}

void mc__ctx_teardown(mc_ctx_t *ctx) {
    (void)ctx;
    teardowns++;
}

/* The context whose worker the test pretends the calling thread is (stream/hostfn.c). */
static const mc_ctx_t *worker_of;

bool mc__ctx_on_worker(const mc_ctx_t *ctx) {
    return ctx != nullptr && ctx == worker_of;
}

static int is_active(int dev) {
    unsigned flags = 0;
    int active = -1;

    EXPECT(mc_device_primary_ctx_get_state(dev, &flags, &active) == MC_OK);
    return active;
}

int main(void) {
    mc_ctx_t *a = nullptr;
    mc_ctx_t *b = nullptr;
    mc_ctx_t *c = nullptr;
    unsigned flags = 7;
    int active = -1;

    /* Before any retain: inactive, flags 0, nothing to release. */
    EXPECT(mc_device_primary_ctx_get_state(0, &flags, &active) == MC_OK);
    EXPECT(flags == 0 && active == 0);
    EXPECT(mc_device_primary_ctx_release(0) == MC_ECONTEXT);
    EXPECT(mc_device_primary_ctx_reset(0) == MC_OK && teardowns == 0);

    /* The first retain builds with libcuda's features; the second shares. */
    EXPECT(mc_device_primary_ctx_retain(&a, 0) == MC_OK && a != nullptr);
    EXPECT(builds == 1);
    EXPECT(built_features == (MC_FEATURES_BASIC | MC_FEAT_BIT(MC_FEAT_KERNEL_LAUNCH)));
    EXPECT(a->primary && !a->destroyed);
    EXPECT(mc_device_primary_ctx_retain(&b, 0) == MC_OK && b == a && builds == 1);
    EXPECT(is_active(0) == 1);

    /* One release keeps it; a reset tears it down, keeps the handle valid
     * and destroyed, and keeps the count. */
    EXPECT(mc_device_primary_ctx_release(0) == MC_OK && teardowns == 0);
    EXPECT(mc_device_primary_ctx_reset(0) == MC_OK && teardowns == 1);
    EXPECT(a->primary && a->destroyed && a->features == 0);
    EXPECT(is_active(0) == 0);
    EXPECT(mc_device_primary_ctx_reset(0) == MC_OK && teardowns == 1);

    /* The next retain rebuilds into the same handle; two references are now
     * held, so the first release keeps it and the second tears it down. */
    EXPECT(mc_device_primary_ctx_retain(&c, 0) == MC_OK && c == a && builds == 2);
    EXPECT(!a->destroyed && a->primary);
    EXPECT(mc_device_primary_ctx_release(0) == MC_OK && teardowns == 1 && is_active(0) == 1);
    EXPECT(mc__primary_fini(a) == MC_OK && teardowns == 2 && is_active(0) == 0);
    EXPECT(mc_device_primary_ctx_release(0) == MC_ECONTEXT);

    /* From its own worker a release or reset would join the thread it runs on: refused, and
     * nothing is torn down.  Off the worker, the release goes through. */
    EXPECT(mc_device_primary_ctx_retain(&c, 0) == MC_OK && c == a && builds == 3);
    worker_of = a;
    EXPECT(mc_device_primary_ctx_release(0) == MC_ENOT_PERMITTED && teardowns == 2);
    EXPECT(mc_device_primary_ctx_reset(0) == MC_ENOT_PERMITTED && teardowns == 2 &&
           is_active(0) == 1);
    worker_of = nullptr;
    EXPECT(mc_device_primary_ctx_release(0) == MC_OK && teardowns == 3 && is_active(0) == 0);

    /* A failed build leaves the handle destroyed and takes no reference. */
    build_status = MC_EIOCTL;
    EXPECT(mc_device_primary_ctx_retain(&c, 0) == MC_EIOCTL && c == nullptr);
    EXPECT(a->destroyed && is_active(0) == 0);
    EXPECT(mc_device_primary_ctx_release(0) == MC_ECONTEXT);
    build_status = MC_OK;

    /* Flags are kept per device, and reported. */
    EXPECT(mc_device_primary_ctx_set_flags(1, 0x4) == MC_OK);
    EXPECT(mc_device_primary_ctx_get_state(1, &flags, &active) == MC_OK && flags == 0x4);
    EXPECT(mc_device_primary_ctx_get_state(0, &flags, &active) == MC_OK && flags == 0);

    /* Ordinals that name no device, and null arguments. */
    EXPECT(mc_device_primary_ctx_retain(&c, 2) == MC_EDEVICE);
    EXPECT(mc_device_primary_ctx_retain(&c, -1) == MC_EDEVICE);
    EXPECT(mc_device_primary_ctx_release(2) == MC_EDEVICE);
    EXPECT(mc_device_primary_ctx_reset(2) == MC_EDEVICE);
    EXPECT(mc_device_primary_ctx_set_flags(2, 0) == MC_EDEVICE);
    EXPECT(mc_device_primary_ctx_get_state(2, &flags, &active) == MC_EDEVICE);
    EXPECT(mc_device_primary_ctx_retain(nullptr, 0) == MC_EINVAL);
    EXPECT(mc_device_primary_ctx_get_state(0, nullptr, &active) == MC_EINVAL);
    EXPECT(mc__primary_fini((mc_ctx_t *)&flags) == MC_EINVAL);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    printf("PASS: primary contexts as libcuda's\n");
    return 0;
}
