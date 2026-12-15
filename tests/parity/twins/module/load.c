/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * load.mc.c — libmc's twin of load.c, every section in the probe's order.
 *
 *   cuModuleLoadData(cubin)   ->  mc_module_load_data
 *   cuModuleGetFunction       ->  mc_module_get_function
 *   cuModuleUnload            ->  mc_module_unload
 *
 * libmc has no loading mode, fatbin, PTX, function attribute, function count,
 * enumeration, global or texture/surface lookup.  Those sections run empty so
 * their labels appear; the card lists each one as a gap.  The probe's globals
 * module has no image here (the kernels build no kernel with global data), so
 * its section is empty too.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <kern_cubins.h> /* generated per architecture (tests/CMakeLists.txt) */
#include <stdio.h>

int main(void) {
    mc_ctx_t *ctx;
    mc_module_t *cubin_a = nullptr;
    mc_module_t *cubin_b = nullptr;
    mc_module_t *globals = nullptr;
    mc_function_t *fill = nullptr;
    mc_function_t *spill = nullptr;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    PARITY_SECTION("cuModuleGetLoadingMode/query") {
        /* libmc has no loading mode. */
    }

    PARITY_SECTION("cuModuleLoadData/cubin/first") {
        PARITY_CHECK(mc_module_load_data(ctx, PARITY_CUBIN(ctx, kern), &cubin_a) == MC_OK);
    }

    PARITY_SECTION("cuModuleLoadData/cubin/second") {
        PARITY_CHECK(mc_module_load_data(ctx, PARITY_CUBIN(ctx, kern), &cubin_b) == MC_OK);
    }

    PARITY_SECTION("cuModuleLoadFatBinary/fatbin") {
        /* libmc has no fatbin path. */
    }

    PARITY_SECTION("cuModuleLoadDataEx/ptx/first") {
        /* libmc has no PTX path, so no JIT. */
    }

    PARITY_SECTION("cuModuleLoadDataEx/ptx/second") {
        /* libmc has no PTX path, so no JIT. */
    }

    PARITY_SECTION("cuModuleGetFunction/fill/first") {
        PARITY_CHECK(mc_module_get_function(cubin_a, "fill", &fill) == MC_OK);
    }

    PARITY_SECTION("cuModuleGetFunction/fill/second") {
        PARITY_CHECK(mc_module_get_function(cubin_a, "fill", &fill) == MC_OK);
    }

    PARITY_SECTION("cuModuleGetFunction/spill") {
        PARITY_CHECK(mc_module_get_function(cubin_a, "spill", &spill) == MC_OK);
    }

    printf("cuModuleGetFunction/spill -> %s\n", spill != nullptr ? "found" : "missing");

    PARITY_SECTION("cuFuncGetAttribute/localSizeBytes") {
        /* libmc has no function attribute query. */
    }

    PARITY_SECTION("cuFuncGetAttribute/maxThreads") {
        /* libmc has no function attribute query. */
    }

    PARITY_SECTION("cuFuncGetAttribute/numRegs") {
        /* libmc has no function attribute query. */
    }

    PARITY_SECTION("cuModuleGetFunctionCount/cubin") {
        /* libmc has no function count. */
    }

    PARITY_SECTION("cuModuleEnumerateFunctions/cubin") {
        /* libmc has no function enumeration. */
    }

    PARITY_SECTION("cuModuleLoadData/globals") {
        /* No image with global data in this build, and libmc refuses one
         * (MC_EUNSUPPORTED): nothing to load. */
    }

    PARITY_SECTION("cuModuleGetGlobal/g_counter") {
        /* libmc has no global lookup. */
    }

    PARITY_SECTION("cuModuleGetTexRef/none") {
        /* libmc has no texture reference lookup. */
    }

    PARITY_SECTION("cuModuleGetSurfRef/none") {
        /* libmc has no surface reference lookup. */
    }

    PARITY_SECTION("cuModuleUnload/ptx") {
        /* libmc has no PTX modules to unload. */
    }

    PARITY_SECTION("cuModuleUnload/ptx/first") {
        /* libmc has no PTX modules to unload. */
    }

    PARITY_SECTION("cuModuleUnload/fatbin") {
        /* libmc has no fatbin modules to unload. */
    }

    PARITY_SECTION("cuModuleUnload/cubin/second") {
        PARITY_CHECK(mc_module_unload(cubin_b) == MC_OK);
    }

    PARITY_SECTION("cuModuleUnload/cubin/first") {
        PARITY_CHECK(mc_module_unload(cubin_a) == MC_OK);
    }

    PARITY_SECTION("cuModuleUnload/globals") {
        PARITY_CHECK(mc_module_unload(globals) == MC_OK);
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
