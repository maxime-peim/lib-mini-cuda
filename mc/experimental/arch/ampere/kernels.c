/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/arch/ampere/kernels.c — the embedded kernels compiled for
 * sm_80 (Ampere GA100), generated from experimental/kernels/ (cmake/LibmcKernels.cmake).
 */

#include "experimental/kernels.h"

#include "experimental/arch/ampere/store_dword_sass.h"

const mc_arch_kernels_t mc__kernels_ampere = {
    .sm_version = 80,
    /* cuobjdump --dump-sass: c[0x0][0x160], c[0x0][0x164] for dst and
     * c[0x0][0x168] for the token; CONSTANT[0] is 364 bytes. */
    .cb0 = {.bytes = 0x16Cu, .off_dst_lo = 0x160u, .off_dst_hi = 0x164u, .off_token = 0x168u},
    /* No sm_owner cubin: that kernel authors a submission and rings the BAR1
     * doorbell, which this architecture has no aperture for. */
    .store_dword = {mc_store_dword_kernel_sass, MC_STORE_DWORD_SASS_LEN, MC_STORE_DWORD_REGS},
};
