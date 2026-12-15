/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_arch_desc_test — invariants every architecture descriptor must satisfy.
 *
 * A descriptor is data, so it can be checked without a GPU.  That matters:
 * most of what a backend gets wrong is a mistyped constant, and the failure
 * mode for a wrong class id or a misplaced doorbell offset is an Xid on
 * hardware nobody may have to hand.
 *
 * Several of these are invariants CLAUDE.md states in prose.  Stating them
 * here as well means a backend that violates one fails the build rather than
 * the GPU.  As backends land, each is added to `all_backends` below and
 * inherits the whole set.
 */
#include "hal/arch.h"
#include "hal/registry.h"
#if MC_ENABLE_EXPERIMENTAL
#include "experimental/cbuf.h"
#include "experimental/kernels.h"
#endif

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;

#define EXPECT_MSG(cond, ...)                                                                      \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* Iterate the real registry rather than a list maintained here.  A backend
 * added to MC_ARCHS inherits every invariant below automatically -- a second
 * list would be one more thing to forget to update, and the failure would be
 * a new backend silently going unchecked. */
static const mc_arch_desc_t *const *all_backends;
static size_t N_BACKENDS;

static void check_one(const mc_arch_desc_t *a) {
    /* Every class id libmc passes to NV_ESC_RM_ALLOC must be populated.  A zero
     * here means the backend forgot a field, and RM would reject the alloc with
     * a status that says nothing about which class was missing. */
    EXPECT_MSG(a->cls.usermode != 0, "%s: cls.usermode is zero", a->name);
    EXPECT_MSG(a->cls.channel_gpfifo != 0, "%s: cls.channel_gpfifo is zero", a->name);
    EXPECT_MSG(a->cls.dma_copy != 0, "%s: cls.dma_copy is zero", a->name);
    EXPECT_MSG(a->cls.compute != 0, "%s: cls.compute is zero", a->name);
    EXPECT_MSG(a->cls.channel_group != 0, "%s: cls.channel_group is zero", a->name);
    EXPECT_MSG(a->cls.vaspace != 0, "%s: cls.vaspace is zero", a->name);
    EXPECT_MSG(a->cls.virtual_memory != 0, "%s: cls.virtual_memory is zero", a->name);

    EXPECT_MSG(a->name != nullptr && a->name[0] != '\0', "backend has no name");
    EXPECT_MSG(a->family != MC_ARCH_UNKNOWN, "%s: family is UNKNOWN", a->name);
    EXPECT_MSG(a->rm_architecture != 0, "%s: rm_architecture is zero", a->name);

    /* The SM block feeds module checks and the QMD's shared-memory config;
     * hal/launch.c picks a carve-out assuming the list is ascending. */
    EXPECT_MSG(a->sm.version != 0, "%s: sm.version is zero", a->name);
    EXPECT_MSG(a->sm.max_warps != 0, "%s: sm.max_warps is zero", a->name);
    EXPECT_MSG(a->sm.smem_count != 0 && a->sm.smem_count <= MC_SM_SMEM_SIZES_MAX,
               "%s: sm.smem_count %u is not in 1..%d", a->name, a->sm.smem_count,
               MC_SM_SMEM_SIZES_MAX);
    for (int i = 1; i < a->sm.smem_count && i < MC_SM_SMEM_SIZES_MAX; i++) {
        EXPECT_MSG(a->sm.smem_kb[i - 1] < a->sm.smem_kb[i], "%s: sm.smem_kb is not ascending at %d",
                   a->name, i);
    }

    /* CLAUDE.md: "The work-submit doorbell is at +0x90 in the mapped USERMODE
     * window."  The offset is a descriptor field so a backend must state it
     * rather than inherit it silently -- but every architecture from Ampere
     * through Blackwell picks up the same virtualRegPhysOffset for both the
     * window base and the register, so the value is the same for all of them.
     * A backend disagreeing is far more likely to be a typo than a discovery;
     * if it ever is a discovery, this assert is the place to record it. */
    EXPECT_MSG(a->lay.vf_doorbell_offset == 0x90, "%s: vf_doorbell_offset is 0x%x, expected 0x90",
               a->name, a->lay.vf_doorbell_offset);

    /* USERD must start on a slot boundary: RM derives the channel's USERD slot
     * from this offset, and a misaligned one silently points the channel at
     * another channel's control area. */
    EXPECT_MSG(a->lay.userd_slot_bytes != 0, "%s: userd_slot_bytes is zero", a->name);
    if (a->lay.userd_slot_bytes != 0) {
        EXPECT_MSG(a->lay.userd_offset % a->lay.userd_slot_bytes == 0,
                   "%s: userd_offset 0x%x is not a multiple of the %u-byte slot", a->name,
                   a->lay.userd_offset, a->lay.userd_slot_bytes);
    }

    /* PBDMA masks the GPFIFO put index modulo the ring size, so a non-power-of-
     * two depth wraps to the wrong slot rather than failing loudly. */
    EXPECT_MSG(a->lay.gpfifo_entries != 0 &&
                   (a->lay.gpfifo_entries & (a->lay.gpfifo_entries - 1)) == 0,
               "%s: gpfifo_entries %u is not a power of two", a->name, a->lay.gpfifo_entries);

    /* The shader windows sit inside the reservation, apart, on 16 MiB
     * boundaries (the narrowest window measured, Ampere's), and the
     * reservation's alignment is a power of two gpu/init.c can round to. */
    EXPECT_MSG(a->lay.windows_align != 0 &&
                   (a->lay.windows_align & (a->lay.windows_align - 1)) == 0,
               "%s: windows_align %#llx is not a power of two", a->name,
               (unsigned long long)a->lay.windows_align);
    EXPECT_MSG(a->lay.lmem_window_offset % (16ULL << 20) == 0 &&
                   a->lay.smem_window_offset % (16ULL << 20) == 0 &&
                   a->lay.lmem_window_offset != a->lay.smem_window_offset,
               "%s: shader windows not apart on 16 MiB boundaries", a->name);
    EXPECT_MSG(a->lay.smem_window_align != 0 &&
                   (a->lay.smem_window_align & (a->lay.smem_window_align - 1)) == 0,
               "%s: smem_window_align %#llx is not a power of two", a->name,
               (unsigned long long)a->lay.smem_window_align);
    /* The shared window is taken to be smem_window_align wide (16 MiB on
     * Ampere, 4 GiB on Hopper), and gpu/init.c rounds its start up from a base
     * aligned only to windows_align: in the worst case it still fits. */
    EXPECT_MSG(a->lay.lmem_window_offset + (16ULL << 20) <= a->lay.smem_window_offset &&
                   a->lay.smem_window_offset + 2 * a->lay.smem_window_align -
                           (a->lay.smem_window_align < a->lay.windows_align
                                ? a->lay.smem_window_align
                                : a->lay.windows_align) <=
                       a->lay.windows_bytes,
               "%s: a shader window runs past the %#llx-byte reservation", a->name,
               (unsigned long long)a->lay.windows_bytes);

    /* The USERD region has to fit inside the allocation that also holds the
     * GPFIFO ring at offset 0. */
    EXPECT_MSG((uint64_t)a->lay.userd_offset >= (uint64_t)a->lay.gpfifo_entries * 8u,
               "%s: userd_offset 0x%x overlaps the %u-entry GPFIFO ring", a->name,
               a->lay.userd_offset, a->lay.gpfifo_entries);

    EXPECT_MSG(a->lay.big_page_bytes != 0 &&
                   (a->lay.big_page_bytes & (a->lay.big_page_bytes - 1)) == 0,
               "%s: big_page_bytes is not a power of two", a->name);
    EXPECT_MSG(a->lay.vidmem_align_bytes != 0 &&
                   (a->lay.vidmem_align_bytes & (a->lay.vidmem_align_bytes - 1)) == 0,
               "%s: vidmem_align_bytes is not a power of two", a->name);
    EXPECT_MSG(a->lay.usermode_window_bytes != 0, "%s: usermode_window_bytes is zero", a->name);

    /* Every hook must be present.  These are called without a nullptr check on
     * the hot path -- a missing one is a null dereference inside submission,
     * which is a far worse failure than a build error. */
    EXPECT_MSG(a->ops != nullptr, "%s: has no ops table", a->name);
    if (a->ops != nullptr) {
        EXPECT_MSG(a->ops->alloc_usermode != nullptr, "%s: ops.alloc_usermode is NULL", a->name);
        EXPECT_MSG(a->ops->userd_set_gpput != nullptr, "%s: ops.userd_set_gpput is NULL", a->name);
        EXPECT_MSG(a->ops->userd_get_gpput != nullptr, "%s: ops.userd_get_gpput is NULL", a->name);
        EXPECT_MSG(a->ops->userd_try_get_gpget != nullptr, "%s: ops.userd_try_get_gpget is NULL",
                   a->name);
    }

    if (a->ops != nullptr && a->ops->userd_try_get_gpget != nullptr) {
        uint32_t probe_userd[64] = {};
        uint32_t got = 0xffffffffu;
        /* nullptr arguments must be rejected rather than dereferenced. */
        EXPECT_MSG(a->ops->userd_try_get_gpget(nullptr, &got) == false,
                   "%s: userd_try_get_gpget accepted a NULL USERD", a->name);
        EXPECT_MSG(a->ops->userd_try_get_gpget(probe_userd, nullptr) == false,
                   "%s: userd_try_get_gpget accepted a NULL out-pointer", a->name);
    }

    /* Compute support is optional -- an architecture may have no backend for it
     * -- but a partial one is a latent crash: the caller checks the pointer,
     * not each field. */
    if (a->compute != nullptr) {
        EXPECT_MSG(a->compute->build_qmd != nullptr,
                   "%s: compute ops present but build_qmd is NULL", a->name);
        EXPECT_MSG(a->compute->qmd_bytes != 0, "%s: compute.qmd_bytes is zero", a->name);
        EXPECT_MSG(a->compute->qmd_align != 0 &&
                       (a->compute->qmd_align & (a->compute->qmd_align - 1)) == 0,
                   "%s: compute.qmd_align %u is not a power of two", a->name,
                   a->compute->qmd_align);
        EXPECT_MSG(a->compute->cbuf_align != 0 &&
                       (a->compute->cbuf_align & (a->compute->cbuf_align - 1)) == 0,
                   "%s: compute.cbuf_align %u is not a power of two", a->name,
                   a->compute->cbuf_align);
        EXPECT_MSG(a->compute->version_major != 0, "%s: compute.version_major is zero", a->name);
#if MC_ENABLE_EXPERIMENTAL
        /* The embedded kernels' arguments must lie inside the cb0 the launch
         * binds, at the offsets nvcc gave this SM (experimental/kernels.h):
         * a table carried over from another SM is the mistake this catches. */
        const mc_kernel_cb0_t *cb0 = &mc__kernels_for(a)->cb0;
        if (mc__kernels_for(a)->store_dword.bytes != nullptr) {
            uint32_t want = a->sm.version >= 90 ? 0x210u : 0x160u;
            EXPECT_MSG(cb0->off_dst_lo + 4 <= cb0->bytes && cb0->off_dst_hi + 4 <= cb0->bytes &&
                           cb0->off_token + 4 <= cb0->bytes,
                       "%s: a cb0 argument offset lies past cb0 bytes %u", a->name, cb0->bytes);
            EXPECT_MSG(cb0->off_dst_lo == want && cb0->off_dst_hi == want + 4 &&
                           cb0->off_token == want + 8,
                       "%s: sm_%u cb0 arguments at %#x, cuobjdump reads them at %#x", a->name,
                       (unsigned)a->sm.version, cb0->off_dst_lo, want);
            EXPECT_MSG(mc__cb0_alloc_bytes(a) >= cb0->off_token + 4u &&
                           mc__cb0_alloc_bytes(a) % a->compute->cbuf_align == 0,
                       "%s: the cb0 allocation does not cover its token offset", a->name);
        }
#endif

        /* Build one and check it is not left blank: a builder that silently does
         * nothing would launch a QMD of zeroes, which SKED dereferences as
         * program address 0 -- an Xid 31, not an error return. */
        if (a->compute->build_qmd != nullptr && a->compute->qmd_bytes <= 512) {
            uint8_t qmd[512] = {};
            uint32_t i;
            uint32_t nonzero = 0;
            struct mc_launch_desc l = {.prog_gpu_va = 0x1234567800ULL,
                                       .register_count = 8,
                                       .cb0_gpu_va = 0x9abcdef00ULL,
                                       .cb0_bytes = 0x100,
                                       .grid = {1, 1, 1},
                                       .block = {1, 1, 1}};
            a->compute->build_qmd(qmd, &l);
            for (i = 0; i < a->compute->qmd_bytes; i++) {
                nonzero += qmd[i] != 0;
            }

            EXPECT_MSG(nonzero > 0, "%s: build_qmd produced an all-zero QMD", a->name);
        }
    }

    /* A BAR1-mapped usermode window can only be requested where the class
     * actually takes parameters -- bBar1Mapping lives in that struct.  A
     * backend claiming BAR1 capability without parameters would allocate a
     * BAR0 window and then install a doorbell PTE against the wrong aperture. */
    if (a->cap.usermode_bar1_capable) {
        EXPECT_MSG(a->cap.usermode_takes_params,
                   "%s: claims BAR1 usermode but not usermode_takes_params", a->name);
    }
}

/* Do two backends' implementation masks admit a common implementation?
 * A mask of 0 means "any implementation of this architecture", so it overlaps
 * with everything on the same architecture, including another 0. */
static bool impl_masks_overlap(NvU32 a, NvU32 b) {
    if (a == 0 || b == 0) {
        return true;
    }

    return (a & b) != 0;
}

/* Two backends must never claim the same chip, or detection becomes
 * order-dependent -- whichever sits earlier in the registry table wins, and
 * the other is dead code that looks live.
 *
 * The identity that matters is (rm_architecture, rm_impl_mask), NOT the
 * family.  This check used to compare families, which held only while every
 * architecture had exactly one backend.  GA100 and GA10x are both
 * MC_ARCH_AMPERE and both report architecture 0x170 -- they are genuinely the
 * same family and must be distinguished by implementation.  That is precisely
 * the case a family comparison cannot see, and the case that bit: an A2
 * (GA107) was claimed by the GA100 backend, whose mask was 0, and failed on
 * the class list. */
static void check_distinct(void) {
    size_t i;
    size_t j;
    for (i = 0; i < N_BACKENDS; i++) {
        for (j = i + 1; j < N_BACKENDS; j++) {
            const mc_arch_desc_t *a = all_backends[i];
            const mc_arch_desc_t *b = all_backends[j];

            if (a->rm_architecture == b->rm_architecture) {
                EXPECT_MSG(!impl_masks_overlap(a->rm_impl_mask, b->rm_impl_mask),
                           "backends %s and %s both claim architecture 0x%x with "
                           "overlapping implementation masks (0x%x and 0x%x); "
                           "detection would depend on registry order",
                           a->name, b->name, (unsigned)a->rm_architecture,
                           (unsigned)a->rm_impl_mask, (unsigned)b->rm_impl_mask);
            }

            EXPECT_MSG(strcmp(a->name, b->name) != 0, "two backends are both named %s", a->name);
        }
    }
}

int main(void) {
    size_t i;
    all_backends = mc__arch_registry(&N_BACKENDS);
    EXPECT_MSG(N_BACKENDS > 0, "registry is empty");
    for (i = 0; i < N_BACKENDS; i++) {
        check_one(all_backends[i]);
    }

    check_distinct();

    if (failures) {
        printf("%d architecture-descriptor invariant(s) violated\n", failures);
        return 1;
    }

    printf("PASS: architecture descriptors (%zu backend%s)\n", N_BACKENDS,
           N_BACKENDS == 1 ? "" : "s");
    return 0;
}
