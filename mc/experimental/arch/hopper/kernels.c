/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/arch/hopper/kernels.c — the embedded kernels compiled for
 * sm_90 (Hopper), generated from experimental/kernels/ (cmake/LibmcKernels.cmake).
 */

#include "experimental/kernels.h"

#include "experimental/arch/hopper/sm_owner_sass.h"
#include "experimental/arch/hopper/store_dword_sass.h"

const mc_arch_kernels_t mc__kernels_hopper = {
    .sm_version = 90,
    /* cuobjdump --dump-sass: LDC.64 c[0x0][0x210] for dst and c[0x0][0x218]
     * for the token; CONSTANT[0] is 540 bytes. */
    .cb0 = {.bytes = 0x21Cu, .off_dst_lo = 0x210u, .off_dst_hi = 0x214u, .off_token = 0x218u},
    .sm_owner = {mc_sm_owner_kernel_sass, MC_SM_OWNER_SASS_LEN, MC_SM_OWNER_REGS},
    .store_dword = {mc_store_dword_kernel_sass, MC_STORE_DWORD_SASS_LEN, MC_STORE_DWORD_REGS},
};
