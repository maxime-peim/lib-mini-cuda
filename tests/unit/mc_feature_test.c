/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_feature_test — feature availability derived from an architecture.
 *
 * The interesting cases are the ones no hardware here can exercise.  Ampere
 * and Ada have no BAR1 usermode aperture, so they can never install a
 * doorbell PTE, so the FB carrier and every SM-authored path are permanently
 * unavailable on them -- a property of the silicon, not of any driver.  That
 * is the whole reason feature availability exists, and it can be tested now,
 * against synthetic descriptors, long before either backend is written.
 *
 * Using synthetic descriptors rather than the real ones is deliberate: the
 * question is whether the DERIVATION is right for a given shape of hardware,
 * not what today's single backend happens to claim.
 */
#include "gpu/feature.h"
#include "hal/arch.h"

#include <mc/mc.h>
#if MC_ENABLE_EXPERIMENTAL
#include <mc/mc_experimental.h>
#else
/* mc_experimental.h's numbers, which a stable build cannot include: the test
 * checks that such a build names none of them. */
#define MC_FEAT_CARRIER_SYSMEM ((mc_feature_t)32)
#define MC_FEAT_CARRIER_FB ((mc_feature_t)33)
#define MC_FEAT_COMPUTE_LAUNCH ((mc_feature_t)34)
#define MC_FEAT_XFER_SM ((mc_feature_t)35)
#define MC_FEAT_CE_DOORBELL_RING ((mc_feature_t)36)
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

#define HAS(mask, f) (((mask) & MC_FEAT_BIT(f)) != 0)
/* The doorbell features come with the research paths, so only their build has them. */
#define RESEARCH (MC_ENABLE_EXPERIMENTAL != 0)

/* A QMD builder need not do anything for these tests; only its presence is
 * consulted, as the marker that the architecture has compute support. */
static void stub_build_qmd(uint8_t *q, const struct mc_launch_desc *l) {
    (void)q;
    (void)l;
}

static const mc_compute_ops_t stub_compute = {
    .qmd_bytes = 384,
    .qmd_align = 256,
    .cbuf_align = 0x100,
    .version_major = 4,
    .build_qmd = stub_build_qmd,
};

#if MC_ENABLE_EXPERIMENTAL
#include "experimental/kernels.h"

/* Stand-in cubins, given through the wrapped kernel lookup so the test does
 * not depend on which architectures MC_ARCHS built.  Only presence and length
 * are consulted.  An SM version of 1 has none, as a backend written before
 * its cubins exist. */
static const uint8_t stub_sass[16];
static const mc_arch_kernels_t stub_kernels = {
    .sm_owner = {stub_sass, sizeof(stub_sass), 32},
    .store_dword = {stub_sass, sizeof(stub_sass), 8},
};
static const mc_arch_kernels_t no_kernels;

const mc_arch_kernels_t *__wrap_mc__kernels_for(const mc_arch_desc_t *arch);

const mc_arch_kernels_t *__wrap_mc__kernels_for(const mc_arch_desc_t *arch) {
    return arch->sm.version == 1 ? &no_kernels : &stub_kernels;
}
#endif

/* Hopper-shaped: BAR1 aperture, compute support, both cubins present. */
static const mc_arch_desc_t desc_full = {
    .name = "synthetic-full",
    .cap = {.usermode_bar1_capable = true},
    .sm = {.version = 90},
    .compute = &stub_compute,
};

/* Ampere/Ada-shaped: compute, but no BAR1 usermode aperture. */
static const mc_arch_desc_t desc_no_bar1 = {
    .name = "synthetic-no-bar1",
    .cap = {.usermode_bar1_capable = false},
    .sm = {.version = 80}, /* with an sm_owner stub, for the closure to remove */
    .compute = &stub_compute,
};

/* A device whose class list lacked the compute class. */
static const mc_arch_desc_t desc_no_compute = {
    .name = "synthetic-no-compute",
    .cap = {.usermode_bar1_capable = true},
    .sm = {.version = 90},
    .compute = nullptr,
};

/* A backend written before its cubins were generated: full capability on
 * paper, no compiled kernels.  SASS does not port across SM versions, so this
 * is the normal state of a new backend and must degrade rather than break. */
static const mc_arch_desc_t desc_no_cubins = {
    .name = "synthetic-no-cubins",
    .cap = {.usermode_bar1_capable = true},
    .sm = {.version = 1}, /* an SM no kernel is compiled for */
    .compute = &stub_compute,
};

static void test_full_architecture(void) {
    uint64_t a = mc__features_available(&desc_full);
    EXPECT_MSG(HAS(a, MC_FEAT_XFER_HOST), "full: xfer_host missing");
    EXPECT_MSG(HAS(a, MC_FEAT_HOST_REGISTER), "full: host_register missing");
    EXPECT_MSG(HAS(a, MC_FEAT_CARRIER_SYSMEM) == RESEARCH, "full: carrier_sysmem %s",
               RESEARCH ? "missing" : "in a stable build");
    EXPECT_MSG(HAS(a, MC_FEAT_CARRIER_FB) == RESEARCH, "full: carrier_fb %s",
               RESEARCH ? "missing" : "in a stable build");
    EXPECT_MSG(HAS(a, MC_FEAT_COMPUTE_LAUNCH) == RESEARCH, "full: compute_launch %s",
               RESEARCH ? "missing" : "in a stable build");
    EXPECT_MSG(HAS(a, MC_FEAT_CE_DOORBELL_RING) == RESEARCH, "full: ce_doorbell_ring %s",
               RESEARCH ? "missing" : "in a stable build");
#if MC_ENABLE_EXPERIMENTAL
    EXPECT_MSG(HAS(a, MC_FEAT_XFER_SM), "full: xfer_sm missing in an experimental build");
#else
    EXPECT_MSG(!HAS(a, MC_FEAT_XFER_SM), "full: xfer_sm present in a stable build");
#endif
    printf("PASS: a fully capable architecture offers everything\n");
}

/* The case the whole mechanism exists for. */
static void test_no_bar1_loses_doorbell_paths(void) {
    uint64_t a = mc__features_available(&desc_no_bar1);

    /* Copies still work.  This is the point: an Ampere backend is useful. */
    EXPECT_MSG(HAS(a, MC_FEAT_XFER_HOST), "no-bar1: lost xfer_host");
    EXPECT_MSG(HAS(a, MC_FEAT_HOST_REGISTER), "no-bar1: lost host_register");
    EXPECT_MSG(HAS(a, MC_FEAT_CARRIER_SYSMEM) == RESEARCH, "no-bar1: carrier_sysmem");
    EXPECT_MSG(HAS(a, MC_FEAT_COMPUTE_LAUNCH) == RESEARCH, "no-bar1: lost compute_launch");

    /* Everything that needs a doorbell PTE is gone. */
    EXPECT_MSG(!HAS(a, MC_FEAT_CE_DOORBELL_RING),
               "no-bar1: still offers ce_doorbell_ring without a BAR1 aperture");
    EXPECT_MSG(!HAS(a, MC_FEAT_CARRIER_FB),
               "no-bar1: still offers carrier_fb without a BAR1 aperture");

    /* And so is SM-authored submission, which depends on the doorbell path --
     * this one comes from dependency closure rather than a direct rule, so it
     * is the check that proves the closure works. */
    EXPECT_MSG(!HAS(a, MC_FEAT_XFER_SM),
               "no-bar1: still offers xfer_sm, whose dependency is unavailable");
    printf("PASS: no BAR1 aperture removes every doorbell-dependent feature\n");
}

static void test_no_compute(void) {
    uint64_t a = mc__features_available(&desc_no_compute);
    EXPECT_MSG(HAS(a, MC_FEAT_XFER_HOST), "no-compute: lost xfer_host");
    EXPECT_MSG(!HAS(a, MC_FEAT_COMPUTE_LAUNCH),
               "no-compute: offers compute_launch with no QMD builder");
    EXPECT_MSG(!HAS(a, MC_FEAT_XFER_SM), "no-compute: offers xfer_sm with no QMD builder");
    /* A doorbell ring by the copy engine needs no compute at all. */
    EXPECT_MSG(HAS(a, MC_FEAT_CE_DOORBELL_RING) == RESEARCH,
               "no-compute: lost ce_doorbell_ring, which does not need compute");
    printf("PASS: absent compute support removes only compute-dependent features\n");
}

static void test_missing_cubins(void) {
    uint64_t a = mc__features_available(&desc_no_cubins);

    /* Copies never needed a kernel. */
    EXPECT_MSG(HAS(a, MC_FEAT_XFER_HOST), "no-cubins: lost xfer_host");
    EXPECT_MSG(HAS(a, MC_FEAT_CARRIER_SYSMEM) == RESEARCH, "no-cubins: carrier_sysmem");
    EXPECT_MSG(HAS(a, MC_FEAT_CARRIER_FB) == RESEARCH, "no-cubins: lost carrier_fb");

    /* Anything that launches a kernel needs its bytes. */
    EXPECT_MSG(!HAS(a, MC_FEAT_COMPUTE_LAUNCH),
               "no-cubins: offers compute_launch with no store_dword cubin");
    EXPECT_MSG(!HAS(a, MC_FEAT_XFER_SM), "no-cubins: offers xfer_sm with no sm_owner cubin");
    printf("PASS: absent cubins remove only the features that launch them\n");
}

static void test_dependency_closure_is_total(void) {
    const mc_arch_desc_t *descs[] = {&desc_full, &desc_no_bar1, &desc_no_compute, &desc_no_cubins};
    size_t d;

    /* No feature may ever be available while something it depends on is not.
     * Checked over every shape rather than spot-checked, because the closure
     * is iterative and an ordering mistake in the table would show up as one
     * specific feature surviving. */
    for (d = 0; d < sizeof(descs) / sizeof(descs[0]); d++) {
        uint64_t a = mc__features_available(descs[d]);
        if (HAS(a, MC_FEAT_XFER_SM)) {
            EXPECT_MSG(HAS(a, MC_FEAT_COMPUTE_LAUNCH), "%s: xfer_sm without compute_launch",
                       descs[d]->name);
            EXPECT_MSG(HAS(a, MC_FEAT_CE_DOORBELL_RING), "%s: xfer_sm without ce_doorbell_ring",
                       descs[d]->name);
        }

        if (HAS(a, MC_FEAT_COMPUTE_LAUNCH)) {
            EXPECT_MSG(HAS(a, MC_FEAT_CARRIER_SYSMEM), "%s: compute_launch without carrier_sysmem",
                       descs[d]->name);
        }

        if (HAS(a, MC_FEAT_CE_DOORBELL_RING)) {
            EXPECT_MSG(HAS(a, MC_FEAT_CARRIER_SYSMEM),
                       "%s: ce_doorbell_ring without carrier_sysmem", descs[d]->name);
        }
    }

    printf("PASS: dependency closure holds for every architecture shape\n");
}

static bool named(mc_feature_t f) {
    const char *n = mc_feature_name(f);
    return n != nullptr && n[0] != '\0' && strcmp(n, "invalid") != 0;
}

static void test_names_and_bounds(void) {
    const mc_feature_t research[] = {MC_FEAT_CARRIER_SYSMEM, MC_FEAT_CARRIER_FB,
                                     MC_FEAT_COMPUTE_LAUNCH, MC_FEAT_XFER_SM,
                                     MC_FEAT_CE_DOORBELL_RING};
    unsigned f;

    /* The stable ids are fixed ABI: the research ones were moved out of
     * their way (MC_1.9). */
    EXPECT_MSG(MC_FEAT_XFER_HOST == 0 && MC_FEAT_HOST_REGISTER == 1 && MC_FEAT_KERNEL_LAUNCH == 2 &&
                   MC_FEAT_COUNT == 3,
               "stable feature ids moved");
    for (f = 0; f < MC_FEAT_COUNT; f++) {
        EXPECT_MSG(named((mc_feature_t)f), "feature %u has no name", f);
    }

    for (f = 0; f < sizeof(research) / sizeof(research[0]); f++) {
        EXPECT_MSG(research[f] >= 32 && research[f] < MC_FEAT_LIMIT,
                   "research feature %d outside 32..MC_FEAT_LIMIT", (int)research[f]);
        EXPECT_MSG(named(research[f]) == RESEARCH, "research feature %d: named %d in a %s build",
                   (int)research[f], (int)named(research[f]), RESEARCH ? "research" : "stable");
    }

    /* Ids with no feature must be reported, not indexed. */
    EXPECT_MSG(!named((mc_feature_t)MC_FEAT_COUNT), "the id after the stable features was named");
    EXPECT_MSG(!named((mc_feature_t)31), "id 31 was named");
    EXPECT_MSG(!named((mc_feature_t)MC_FEAT_LIMIT), "MC_FEAT_LIMIT was named");
    EXPECT_MSG(mc__features_available(nullptr) == 0, "a NULL architecture offered features");
    printf("PASS: feature names and bounds\n");
}

/* A request brings what it is built on (mc_init_params_t.features). */
static void test_requested_closure(void) {
    uint64_t sm = mc__features_requested(MC_FEAT_BIT(MC_FEAT_XFER_SM));

    EXPECT_MSG(mc__features_requested(MC_FEATURES_BASIC) == MC_FEATURES_BASIC,
               "the basic set grew");
    if (RESEARCH) {
        EXPECT_MSG(HAS(sm, MC_FEAT_COMPUTE_LAUNCH) && HAS(sm, MC_FEAT_CE_DOORBELL_RING) &&
                       HAS(sm, MC_FEAT_CARRIER_SYSMEM),
                   "xfer_sm did not bring its dependencies");
    } else {
        EXPECT_MSG(sm == MC_FEAT_BIT(MC_FEAT_XFER_SM), "an unknown feature brought others");
    }

    printf("PASS: a request brings its dependencies\n");
}

int main(void) {
    test_full_architecture();
    test_no_bar1_loses_doorbell_paths();
    test_no_compute();
    test_missing_cubins();
    test_dependency_closure_is_total();
    test_names_and_bounds();
    test_requested_closure();

    if (failures) {
        printf("%d feature check(s) failed\n", failures);
        return 1;
    }

    return 0;
}
