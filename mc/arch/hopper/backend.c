/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * arch/hopper/backend.c — the Hopper (GH100) architecture descriptor.
 *
 * The layout fields take their values from the shared macros in
 * base/limits.h, which name the constraint each one encodes.  The VF
 * doorbell offset is the one value written here, because it is a per-backend
 * statement (hal/arch.h gives the derivation).
 *
 * This is what a backend costs: a struct initialiser.  A second architecture
 * that shares Hopper's behaviour is a copy of this file with different class
 * ids.
 */

#include "arch/hopper/copy_cubin.h"
#include "hal/arch.h"

#include <class/cl50a0.h>             /* NV50_MEMORY_VIRTUAL */
#include <class/cl90f1.h>             /* FERMI_VASPACE_A */
#include <class/cla06c.h>             /* KEPLER_CHANNEL_GROUP_A */
#include <class/clc661.h>             /* HOPPER_USERMODE_A */
#include <class/clc86f.h>             /* HOPPER_CHANNEL_GPFIFO_A */
#include <class/clc8b5.h>             /* HOPPER_DMA_COPY_A */
#include <class/clcbc0.h>             /* HOPPER_COMPUTE_A */
#include <ctrl/ctrl2080/ctrl2080mc.h> /* ARCHITECTURE_GH100 */

extern const mc_arch_ops_t mc_arch_hopper_ops;
extern const mc_compute_ops_t mc_arch_hopper_compute;
#include "base/limits.h"

const mc_arch_desc_t mc_arch_hopper = {
    .name = "hopper",
    .family = MC_ARCH_HOPPER,

    .rm_architecture = NV2080_CTRL_MC_ARCH_INFO_ARCHITECTURE_GH100, /* 0x180 */
    /* Any GH100 implementation.  Discrete H100 parts (PCIe, SXM, NVL) all
     * report IMPLEMENTATION_GH100 = 0, and GH100_SOC (Grace Hopper) exposes
     * the same RM class set, so there is nothing to gain by rejecting it --
     * the class list is verified separately, which is the check that
     * actually matters. */
    .rm_impl_mask = 0,

    .cls =
        {
            .usermode = HOPPER_USERMODE_A,             /* 0xC661 */
            .channel_gpfifo = HOPPER_CHANNEL_GPFIFO_A, /* 0xC86F */
            .dma_copy = HOPPER_DMA_COPY_A,             /* 0xC8B5 */
            .compute = HOPPER_COMPUTE_A,               /* 0xCBC0 */
            .channel_group = KEPLER_CHANNEL_GROUP_A,   /* 0xA06C */
            .vaspace = FERMI_VASPACE_A,                /* 0x90F1 */
            .virtual_memory = NV50_MEMORY_VIRTUAL,     /* 0x50A0 */
        },

    .lay =
        {
            /* 512-byte USERD slots; libmc places USERD at slot 16 of its
             * combined GPFIFO+USERD allocation, matching libcuda's placement. */
            .userd_slot_bytes = 512,
            .userd_offset = MC_USERD_OFFSET,
            /* BAR1 usermode window; the offset is the one in hal/arch.h. */
            .vf_doorbell_offset = 0x90,
            .usermode_window_bytes = MC_USERMODE_SIZE,
            .big_page_bytes = MC_VA_POOL_ALIGN_BYTES,
            .vidmem_align_bytes = MC_VIDMEM_ALIGN_BYTES,
            .gpfifo_entries = MC_GPFIFO_ENTRIES,
            /* measured: H100 PCIe 615.71.09; varies with the architecture's
             * windows.  libcuda's 0x204000000-byte reservation at
             * 0x7f5248000000, the local window at +16 MiB and the shared one
             * at 0x7f5300000000, the first 4 GiB boundary in it: 4 GiB of
             * slack, the 4 GiB window, 64 MiB more (gVisor init/ctx_create). */
            .windows_bytes = 0x204000000ULL,
            .windows_align = 32ULL << 20,
            .lmem_window_offset = 16ULL << 20,
            .smem_window_offset = 48ULL << 20,
            .smem_window_align = 4ULL << 30,
        },

    /* sm_90.  Carve-outs and warps from NVK (see struct mc_arch_sm). */
    .sm = {.version = 90,
           .max_warps = 64,
           .smem_count = 10,
           .smem_kb = {0, 8, 16, 32, 64, 100, 132, 164, 196, 228}},

    .ops = &mc_arch_hopper_ops,
    .compute = &mc_arch_hopper_compute,
    .kernels = {.copy = mc_copy_cubin, .copy_bytes = sizeof(mc_copy_cubin)},

    .cap =
        {
            /* HOPPER_USERMODE_A is RS_OPTIONAL(NV_HOPPER_USERMODE_A_PARAMS) and
             * libmc allocates both the BAR0 and BAR1 windows; the BAR1 one
             * carries the doorbell PTE the SM-authored paths depend on. */
            .usermode_takes_params = true,
            .usermode_bar1_capable = true,

            /* NVC86F has GP_ENTRY0_PB_EXTENDED_BASE_OPERAND. */
            .gpfifo_has_ext_base = true,

            /* NV_RAMRL_ENTRY_CHAN_USERD_PTR_HI_HW is 20 bits on GH100
             * (swref/published/hopper/gh100/dev_ram.h:28), covering the full 2^52
             * physical range, so USERD may live in sysmem and the sysmem carrier
             * needs no special placement.  Ampere's field is 8 bits and does not
             * -- see the field comment in hal/arch.h. */
            .userd_requires_vidmem = false,
        },
};
