/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * launch.mc.c — libmc's twin of launch.c, every section in the probe's order.
 *
 *   cuLaunchKernel       ->  mc_launch_kernel on the default stream
 *   cuLaunch, cuLaunchGrid, cuLaunchGridAsync, cuLaunchKernelEx,
 *   cuLaunchCooperativeKernel
 *                        ->  the closest mc_launch_kernel with the same grid and
 *                            block: libmc has no separate entry point for them
 *
 * The spill kernel uses local memory, which libmc refuses at launch
 * (MC_EUNSUPPORTED); its return value is printed instead of checked.  libmc has
 * no cache or shared-memory configuration, no cluster launch and no parameter
 * block API; those sections run empty so their labels appear.  The card lists
 * each one as a gap.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <kern_cubins.h> /* generated per architecture (tests/CMakeLists.txt) */
#include <stdio.h>

#define THREADS 256
#define BLOCKS 64
#define BYTES (BLOCKS * THREADS * sizeof(int))

int main(void) {
    mc_status_t rc;
    mc_ctx_t *ctx;
    mc_module_t *mod = nullptr;
    mc_function_t *fill = nullptr;
    mc_function_t *spill = nullptr;
    void *buf;
    int v = 7;
    int n = 3;
    void *args[] = {&buf, &v};
    void *spill_args[] = {&buf, &n};

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_module_load_data(ctx, PARITY_CUBIN(ctx, kern), &mod) == MC_OK);
    PARITY_CHECK(mc_module_get_function(mod, "fill", &fill) == MC_OK);
    PARITY_CHECK(mc_module_get_function(mod, "spill", &spill) == MC_OK);
    rc = mc_malloc_device(ctx, BYTES, &buf);
    PARITY_CHECK(buf != nullptr);

    PARITY_SECTION("cuLaunchKernel/fill/first") {
        rc = mc_launch_kernel(fill, BLOCKS, 1, 1, THREADS, 1, 1, 0, nullptr, args);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_SECTION("cuLaunchKernel/fill/second") {
        rc = mc_launch_kernel(fill, BLOCKS, 1, 1, THREADS, 1, 1, 0, nullptr, args);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_SECTION("cuLaunchKernel/spill/first") {
        rc = mc_launch_kernel(spill, BLOCKS, 1, 1, THREADS, 1, 1, 0, nullptr, spill_args);
    }

    printf("cuLaunchKernel/spill/first -> %d\n", (int)rc);

    PARITY_SECTION("cuLaunchKernel/spill/second") {
        rc = mc_launch_kernel(spill, BLOCKS, 1, 1, THREADS, 1, 1, 0, nullptr, spill_args);
    }

    PARITY_SECTION("cuFuncSetCacheConfig/fill") {
        /* libmc has no per-function cache configuration. */
    }

    PARITY_SECTION("cuFuncSetSharedMemConfig/fill") {
        /* libmc has no per-function shared-memory bank configuration. */
    }

    PARITY_SECTION("cuFuncSetAttribute/maxDynamicShared") {
        /* libmc takes dynamic shared memory per launch, not per function. */
    }

    /* Four blocks: the closest launch to the probe's cooperative one. */
    PARITY_SECTION("cuLaunchCooperativeKernel/fill") {
        rc = mc_launch_kernel(fill, 4, 1, 1, THREADS, 1, 1, 0, nullptr, args);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_SECTION("cuLaunchKernelEx/fill/no-attributes") {
        rc = mc_launch_kernel(fill, BLOCKS, 1, 1, THREADS, 1, 1, 0, nullptr, args);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_SECTION("cuLaunchKernelEx/fill/cluster2") {
        /* libmc has no cluster launch: the plain launch runs instead, so the
         * status is libmc's, not the refusal libcuda reports. */
        rc = mc_launch_kernel(fill, BLOCKS, 1, 1, THREADS, 1, 1, 0, nullptr, args);
    }

    PARITY_RESULT("cuLaunchKernelEx/fill/cluster2", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuFuncSetBlockShape/fill") {
        /* libmc takes the block shape with each launch. */
    }

    PARITY_SECTION("cuParamSetv/fill") {
        /* libmc takes the arguments with each launch, not a parameter block. */
    }

    PARITY_SECTION("cuParamSeti/fill") {
        /* libmc takes the arguments with each launch, not a parameter block. */
    }

    PARITY_SECTION("cuParamSetSize/fill") {
        /* libmc takes the arguments with each launch, not a parameter block. */
    }

    PARITY_SECTION("cuLaunchGrid/fill") {
        rc = mc_launch_kernel(fill, BLOCKS, 1, 1, THREADS, 1, 1, 0, nullptr, args);
    }

    PARITY_RESULT("cuLaunchGrid/fill", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuParamSetf/fill") {
        /* libmc takes the arguments with each launch, not a parameter block. */
    }

    PARITY_SECTION("cuLaunch/fill") {
        rc = mc_launch_kernel(fill, 1, 1, 1, THREADS, 1, 1, 0, nullptr, args);
    }

    PARITY_RESULT("cuLaunch/fill", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuLaunchGridAsync/fill") {
        rc = mc_launch_kernel(fill, BLOCKS, 1, 1, THREADS, 1, 1, 0, nullptr, args);
    }

    PARITY_RESULT("cuLaunchGridAsync/fill", "%s", parity_mc_status(rc));

    PARITY_CHECK(mc_free(ctx, buf) == MC_OK);
    PARITY_CHECK(mc_module_unload(mod) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
