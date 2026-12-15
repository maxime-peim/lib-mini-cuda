/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_info.mc.c — libmc's twin of mem_info.c: the same sections, made with
 * libmc's nearest calls, so `parity diff memory/mem_info` compares them.
 *
 *   cuMemGetInfo     ->  mc_mem_get_info
 *   cuMemAllocPitch  ->  mc_malloc_pitch(..., &pitch)
 *   cuMemAlloc       ->  mc_malloc_device(ctx, n)
 *   cuMemFree        ->  mc_free
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>

static const struct {
    const char *name;
    size_t width;
    size_t height;
    unsigned elem;
} pitched[] = {
    {"100x10x4", 100, 10, 4},
    {"1000x100x4", 1000, 100, 4},
    {"1000x100x8", 1000, 100, 8},
    {"4096x64x4", 4096, 64, 4},
};

/* A failed mc_malloc_* returns a status and a NULL pointer; the status names the failure. */
static void report_ptr(const char *label, mc_status_t rc, const void *p) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(p != nullptr);
}

static void report_mc(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
}

static void report_free(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

int main(void) {
    mc_ctx_t *ctx;
    void *pit[sizeof(pitched) / sizeof(pitched[0])];
    size_t pitch[sizeof(pitched) / sizeof(pitched[0])] = {};
    size_t free0;
    size_t total0;
    size_t free1;
    size_t total1;
    mc_status_t rc;
    char label[96];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    PARITY_SECTION("cuMemGetInfo/first") {
        rc = mc_mem_get_info(ctx, &free0, &total0);
    }

    report_mc("cuMemGetInfo/first", rc);
    PARITY_SECTION("cuMemGetInfo/second") {
        rc = mc_mem_get_info(ctx, &free1, &total1);
    }

    report_mc("cuMemGetInfo/second", rc);
    PARITY_RESULT("cuMemGetInfo/first/total", "%zu", total0);
    PARITY_RESULT("cuMemGetInfo/second/total", "%zu", total1);
    printf("cuMemGetInfo -> total %zu free %zu (second free %zu)\n", total0, free0, free1);

    for (size_t i = 0; i < sizeof(pitched) / sizeof(pitched[0]); i++) {
        snprintf(label, sizeof(label), "cuMemAllocPitch/%s", pitched[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_pitch(ctx, pitched[i].width, pitched[i].height, pitched[i].elem,
                                 &pitch[i], &pit[i]);
        }

        PARITY_RESULT(label, "%s pitch %zu", parity_mc_status(rc), pitch[i]);
        PARITY_CHECK(pit[i] != nullptr);
        printf("%s -> ptr 0x%llx pitch %zu\n", label, (unsigned long long)(uintptr_t)pit[i],
               pitch[i]);
    }

    {
        void *plain = nullptr;
        mc_status_t freed = MC_OK; /* unset when the allocation fails, which exits first */

        PARITY_SECTION("cuMemAlloc/pitched-equivalent") {
            rc = mc_malloc_device(ctx, pitched[0].height * pitch[0], &plain);
            if (plain != nullptr) {
                freed = mc_free(ctx, plain);
            }
        }

        report_ptr("cuMemAlloc/pitched-equivalent", rc, plain);
        report_free("cuMemFree/pitched-equivalent", freed);
    }

    for (size_t i = 0; i < sizeof(pitched) / sizeof(pitched[0]); i++) {
        snprintf(label, sizeof(label), "cuMemFree/pitched/%s", pitched[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, pit[i]);
        }

        report_free(label, rc);
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
