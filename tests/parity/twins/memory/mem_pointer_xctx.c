/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pointer_xctx.mc.c — mem_pointer_xctx.c against libmc: a pointer looked
 * up from a context that does not own it, or from none.
 *
 *   cuDevicePrimaryCtxRetain / Release  ->  mc_init / mc_init_ex, mc_fini
 *   cuCtxSetCurrent(c); cuPointer...    ->  mc_pointer_get_attribute(c, ...)
 *   no current context                  ->  mc_pointer_get_attribute(nullptr, ...)
 *   cuCtxCreate on ordinal 0            ->  parity_mc_init (mc_init_ex: a
 *                                           context of its own, as cuCtxCreate)
 *
 * libmc has no current context, so a lookup cannot leave one, and no primary
 * context to activate: current-after and the primary's state print what is
 * true of libmc by construction.
 *
 * Needs two GPUs visible.
 */

#define _POSIX_C_SOURCE 200809L

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define LOOKUPS 100000
#define RUNS 5
#define ATTR_CONTEXT ((mc_pointer_attr_t)1)

static mc_ctx_t *ctx0;
static mc_ctx_t *ctx1;

static void lookup(const char *label, mc_ctx_t *from, const void *p) {
    mc_ctx_t *owner = nullptr;
    int ordinal = -1;
    mc_status_t rc;
    mc_status_t rc2;

    PARITY_SECTION(label) {
        rc = mc_pointer_get_attribute(from, p, ATTR_CONTEXT, &owner);
        rc2 = mc_pointer_get_attribute(from, p, MC_POINTER_ATTR_DEVICE_ORDINAL, &ordinal);
    }

    PARITY_RESULT(label, "%s %s owner %s ordinal %d", parity_mc_status(rc), parity_mc_status(rc2),
                  owner == ctx0      ? "ctx0"
                  : owner == ctx1    ? "ctx1"
                  : owner == nullptr ? "none"
                                     : "other",
                  ordinal);
}

static int cmp(const void *a, const void *b) {
    double x = *(const double *)a;
    double y = *(const double *)b;

    return (x > y) - (x < y);
}

/* Median nanoseconds per lookup of `p`, made from `from`. */
static double per_lookup(mc_ctx_t *from, const void *p) {
    double t[RUNS];
    int ordinal;

    for (int r = 0; r < RUNS; r++) {
        struct timespec a;
        struct timespec b;

        clock_gettime(CLOCK_MONOTONIC, &a);
        for (int i = 0; i < LOOKUPS; i++) {
            PARITY_CHECK(mc_pointer_get_attribute(from, p, MC_POINTER_ATTR_DEVICE_ORDINAL,
                                                  &ordinal) == MC_OK);
        }

        clock_gettime(CLOCK_MONOTONIC, &b);
        t[r] = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / LOOKUPS;
    }

    qsort(t, RUNS, sizeof(t[0]), cmp);
    return t[RUNS / 2];
}

int main(void) {
    mc_init_params_t on1 = {
        .size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES, .device = 1};
    void *p0;
    void *p1;
    static void *many[10000];
    int made = 0;
    int n = 0;

    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&n) == MC_OK);
    PARITY_CHECK(n >= 2);
    PARITY_CHECK(parity_mc_init(&ctx0) == MC_OK);
    PARITY_CHECK(mc_init_ex(&ctx1, &on1) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx0, 4096, &p0) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx1, 4096, &p1) == MC_OK);

    lookup("cuPointerGetAttribute/xctx/own", ctx0, p0);
    lookup("cuPointerGetAttribute/xctx/other", ctx1, p0);
    lookup("cuPointerGetAttribute/xctx/no-ctx", nullptr, p0);
    lookup("cuPointerGetAttribute/xctx/no-ctx/interior", nullptr, (const char *)p0 + 100);
    {
        uint64_t dp = 0;
        mc_status_t rc;

        PARITY_SECTION("cuPointerGetAttribute/xctx/no-ctx/device-pointer") {
            rc = mc_pointer_get_attribute(nullptr, p0, MC_POINTER_ATTR_DEVICE_POINTER, &dp);
        }

        PARITY_RESULT("cuPointerGetAttribute/xctx/no-ctx/device-pointer", "%s %s",
                      parity_mc_status(rc),
                      dp == (uintptr_t)p0 ? "the pointer"
                      : dp == 0           ? "0"
                                          : "other");
        PARITY_RESULT("cuPointerGetAttribute/xctx/no-ctx/current-after", "none");
    }

    for (int want = 10; want <= 10000; want *= (want == 10 ? 100 : 10)) {
        double own;
        double other;
        double mine;

        for (; made < want; made++) {
            PARITY_CHECK(mc_malloc_device(ctx0, 4096, &many[made]) == MC_OK);
        }

        own = per_lookup(ctx0, many[made / 2]);
        other = per_lookup(ctx1, many[made / 2]);
        mine = per_lookup(ctx1, p1);
        printf(
            "timing %d allocations in ctx0: own %.1f ns, from ctx1 %.1f ns, ctx1's own %.1f ns\n",
            made, own, other, mine);
    }

    PARITY_CHECK(mc_fini(ctx0) == MC_OK);
    lookup("cuPointerGetAttribute/xctx/owner-released", ctx1, p0);

    /* A new context on ordinal 0, after the first went. */
    {
        mc_ctx_t *own;
        mc_ctx_t *owner = nullptr;
        void *pn;
        mc_status_t rc;

        PARITY_CHECK(parity_mc_init(&own) == MC_OK);
        PARITY_CHECK(mc_malloc_device(own, 4096, &pn) == MC_OK);
        PARITY_SECTION("cuPointerGetAttribute/xctx/no-ctx/non-primary") {
            rc = mc_pointer_get_attribute(nullptr, pn, ATTR_CONTEXT, &owner);
        }

        PARITY_RESULT("cuPointerGetAttribute/xctx/no-ctx/non-primary",
                      "%s owner %s, ordinal 0 primary inactive", parity_mc_status(rc),
                      owner == own       ? "its context"
                      : owner == nullptr ? "none"
                                         : "other");
        PARITY_CHECK(mc_fini(own) == MC_OK);
    }

    PARITY_CHECK(mc_fini(ctx1) == MC_OK);
    return 0;
}
