/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/cbuf.c — constant buffer 0 for the embedded kernels.
 *
 * The two embedded demo kernels (store_dword and sm_owner) take the same two
 * arguments, a destination VA and a token, so building their CB0 is: zero the
 * buffer, write three dwords.  Only *where* those dwords go varies, and that
 * is kernel-table data (mc_kernel_cb0_t) rather than behaviour, so
 * one implementation serves every architecture.
 *
 * Arbitrary kernels launched through mc_launch_kernel do not use this.  Their
 * bank starts from the cubin's own image and takes the driver's dimensions and
 * the caller's parameters (module/module.c, fill_cb0).
 *
 * The offsets are properties of the compiled SASS, not of the QMD version:
 * nvcc places kernel parameters at 0x210 on sm_90 but 0x160 on sm_80.  A
 * backend must read its own out of `cuobjdump --dump-sass`.
 *
 * Everything outside the argument dwords stays zero.  On sm_90 that matters
 * beyond tidiness: the SASS loads a global memory descriptor from
 * c[0x0][0x208] and addresses the store through it, so a stale non-zero value
 * there sends the store to the wrong place.  Zeroing selects raw-VA mode.
 */

#include "experimental/cbuf.h"

#include "base/log.h"
#include "experimental/kernels.h"
#include "hal/arch.h"

#include <stdint.h>
#include <string.h>

uint32_t mc__cb0_alloc_bytes(const mc_arch_desc_t *arch) {
    const mc_kernel_cb0_t *cb0 = &mc__kernels_for(arch)->cb0;
    uint32_t align = arch->compute->cbuf_align;

    return (cb0->bytes + align - 1u) & ~(align - 1u);
}

void mc__cb0_init(const mc_arch_desc_t *arch, uint8_t *cb0) {
    MC_CHECK(arch != nullptr && arch->compute != nullptr && cb0 != nullptr,
             "mc__cb0_init: no compute or CB0");
    memset(cb0, 0, mc__cb0_alloc_bytes(arch));
}

void mc__cb0_set_args(const mc_arch_desc_t *arch, uint8_t *cb0, uint64_t dst_gpu_va,
                      uint32_t token) {
    MC_CHECK(arch != nullptr && cb0 != nullptr, "mc__cb0_set_args: no architecture or CB0");
    const mc_kernel_cb0_t *at = &mc__kernels_for(arch)->cb0;

    *(uint32_t *)(cb0 + at->off_dst_lo) = (uint32_t)dst_gpu_va;
    *(uint32_t *)(cb0 + at->off_dst_hi) = (uint32_t)(dst_gpu_va >> 32);
    *(uint32_t *)(cb0 + at->off_token) = token;
}
