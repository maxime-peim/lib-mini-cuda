/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/cbuf.h — constant buffer 0 for the two-argument demo kernels
 * (experimental/cbuf.c).  mc_launch_kernel builds its bank in module/module.c.
 */
#ifndef MC_EXPERIMENTAL_CBUF_H
#define MC_EXPERIMENTAL_CBUF_H

#include "hal/arch.h"

#include <stdint.h>

/* ── Constant buffer 0 ────────────────────────────────────────────────────
 *
 * Both embedded kernels take the same two arguments -- a destination VA and a
 * token -- so CB0 is zero-filled and only those argument dwords are written.
 * Where they go is per-architecture and comes from the compiled SASS; see
 * mc_kernel_cb0_t in experimental/kernels.h.
 *
 * Shared rather than per-backend on purpose: the offsets differ but the
 * procedure does not, and duplicating a memset plus three stores per
 * architecture would be four copies of the same code differing only in
 * constants the kernel table already carries. */

/* Bytes to allocate for `arch`'s constant buffer 0: what its kernels read,
 * rounded up to the alignment the class requires for a bound cbuf. */
uint32_t mc__cb0_alloc_bytes(const mc_arch_desc_t *arch);
void mc__cb0_init(const mc_arch_desc_t *arch, uint8_t *cb0);
void mc__cb0_set_args(const mc_arch_desc_t *arch, uint8_t *cb0, uint64_t dst_gpu_va,
                      uint32_t token);

#endif /* MC_EXPERIMENTAL_CBUF_H */
