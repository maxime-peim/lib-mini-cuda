/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/kernels.h — the research paths' embedded device kernels, by
 * SM version, implemented by experimental/kernels.c and the per-architecture
 * experimental/arch/<arch>/kernels.c.
 *
 * SASS is not portable across SM versions, so each architecture carries its
 * own compiled bytes for each kernel.  A nullptr `bytes` means this build has
 * no cubin for that kernel on that architecture -- a normal state, not an
 * error: it makes the features that need the kernel unavailable, and
 * everything else still works.  Generating a cubin needs nvcc and a toolkit
 * that targets the SM version in question, which is not always to hand when a
 * backend is first written.
 */
#ifndef MC_EXPERIMENTAL_KERNELS_H
#define MC_EXPERIMENTAL_KERNELS_H

#include "hal/arch.h"

#include <stdint.h>

typedef struct {
    const uint8_t *bytes;
    uint32_t len;
    uint32_t regs; /* register count the QMD must request */
} mc_kernel_blob_t;

/* Where the embedded kernels' two arguments -- a destination VA and a token --
 * sit in constant bank 0.  Not a property of the QMD version: nvcc places
 * kernel parameters per SM version, so these are properties of the compiled
 * SASS, read off `cuobjdump --dump-sass` of this architecture's own cubin
 * and never carried over from another:
 *
 *     sm_90           dst 0x210/0x214   token 0x218   (CONSTANT[0] 540 bytes)
 *     sm_80/86/89     dst 0x160/0x164   token 0x168   (CONSTANT[0] 364 bytes)
 *
 * `bytes` is what the kernel reads; mc__cb0_alloc_bytes rounds it up to the
 * class's cbuf_align. */
typedef struct {
    uint32_t bytes;
    uint32_t off_dst_lo;
    uint32_t off_dst_hi;
    uint32_t off_token;
} mc_kernel_cb0_t;

typedef struct {
    uint8_t sm_version;        /* the mc_arch_sm.version they were compiled for */
    mc_kernel_cb0_t cb0;       /* both kernels' argument layout              */
    mc_kernel_blob_t sm_owner; /* SM authors an entire CE submission   */
    /* One thread, one system-scope store to a given address.  Named for what
     * it does rather than for one use of it: pointed at a BAR1 doorbell it
     * rings one, pointed at ordinary memory it is the minimal proof that a
     * kernel launches at all.  Only the second use is available on an
     * architecture without a BAR1 usermode aperture, which is why Ampere and
     * Ada carry this blob and no sm_owner blob. */
    mc_kernel_blob_t store_dword;
} mc_arch_kernels_t;

/* Each architecture's kernels (experimental/arch/<arch>/kernels.c), defined
 * for the architectures MC_ARCHS selects. */
extern const mc_arch_kernels_t mc__kernels_hopper;
extern const mc_arch_kernels_t mc__kernels_ampere;
extern const mc_arch_kernels_t mc__kernels_ampere_ga10x;
extern const mc_arch_kernels_t mc__kernels_ada;

/* The kernels compiled for `arch`'s SM version; one with no blobs for an SM
 * this build has no cubins for. */
const mc_arch_kernels_t *mc__kernels_for(const mc_arch_desc_t *arch);

#endif /* MC_EXPERIMENTAL_KERNELS_H */
