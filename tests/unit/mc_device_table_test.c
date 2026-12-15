/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_device_table_test — the CUDA ordinal rule and the attribute lookup, on
 * literal values.  Both are pure (gpu/device_table.c), so they run without a
 * GPU.  The expected values are the A2 box's measured ones: probe 0 is
 * 0000:5E:00.0 and probe 1 is 0000:60:00.0 (cards/init/cuInit.md).
 */
#include "gpu/device_table.h"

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

/* PCI keys as gpu/init.c packs them: domain << 32 | bus << 16 | slot << 8 | function. */
/* Probe order [5E, 60] (the order GPU_GET_PROBED_IDS gives on this box). */
static const uint64_t probe_5e_60[] = {0x0000005e0000ULL, 0x000000600000ULL};
/* Synthetic UUIDs, one per board: GPU-9b0e5e00-0000-4000-8000-00000000005e (5E) and
 * GPU-7a5e1c00-0000-4000-8000-000000000060 (60). */
static const uint8_t uuids_5e_60[2][16] = {
    {0x9b, 0x0e, 0x5e, 0x00, 0x00, 0x00, 0x40, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x5e},
    {0x7a, 0x5e, 0x1c, 0x00, 0x00, 0x00, 0x40, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x60},
};

static void check_ordinals(const char *label, const uint64_t *keys, int n, const char *visible,
                           int want_count, const int *want) {
    int got[MC_MAX_DEVICES];
    int count = mc__device_ordinals(keys, uuids_5e_60, n, visible, got);

    EXPECT_MSG(count == want_count, "%s: %d ordinals, want %d", label, count, want_count);
    for (int i = 0; i < want_count && i < count; i++) {
        EXPECT_MSG(got[i] == want[i], "%s: ordinal %d is probe %d, want %d", label, i, got[i],
                   want[i]);
    }
}

static void test_ordinals(void) {
    const int unset[] = {0, 1};
    const int reversed[] = {1, 0};
    const int only_pci1[] = {1};
    const int only_pci0[1] = {};
    const int none[1] = {};

    /* Unset: PCI order, 5E first. */
    check_ordinals("unset", probe_5e_60, 2, nullptr, 2, unset);
    /* CUDA_VISIBLE_DEVICES=1,0: PCI index 1 (0000:60:00.0) is ordinal 0. */
    check_ordinals("1,0", probe_5e_60, 2, "1,0", 2, reversed);
    check_ordinals("1", probe_5e_60, 2, "1", 1, only_pci1);
    check_ordinals("0", probe_5e_60, 2, "0", 1, only_pci0);
    /* What libcuda did with each list on the two A2s (2026-12-09): a repeat
     * fails; a number out of range, a token that is not one, or one of the
     * other kind ends the list. */
    check_ordinals("0,0", probe_5e_60, 2, "0,0", -1, none);
    check_ordinals("1,2", probe_5e_60, 2, "1,2", 1, only_pci1);
    check_ordinals("1,2,0", probe_5e_60, 2, "1,2,0", 1, only_pci1);
    check_ordinals("0,x,1", probe_5e_60, 2, "0,x,1", 1, only_pci0);
    check_ordinals("0,1x", probe_5e_60, 2, "0,1x", 2, unset);
    check_ordinals("1, 0", probe_5e_60, 2, "1, 0", 2, reversed);
    check_ordinals("1;0", probe_5e_60, 2, "1;0", 1, only_pci1);
    check_ordinals("-1", probe_5e_60, 2, "-1", 0, none);
    check_ordinals("uuid", probe_5e_60, 2, "GPU-7a5e1c00-0000-4000-8000-000000000060", 1,
                   only_pci1);
    check_ordinals("uuid prefix", probe_5e_60, 2, "GPU-7", 1, only_pci1);
    check_ordinals("uuid upper, no dash", probe_5e_60, 2, "GPU-7A5E1C000000", 1, only_pci1);
    check_ordinals("uuids", probe_5e_60, 2, "GPU-7a5e,GPU-9b0e", 2, reversed);
    check_ordinals("uuid twice", probe_5e_60, 2, "GPU-7a5e,GPU-7a5e", -1, none);
    check_ordinals("uuid then index", probe_5e_60, 2, "GPU-7a5e,0", 1, only_pci1);
    check_ordinals("index then uuid", probe_5e_60, 2, "0,GPU-7a5e", 1, only_pci0);
    check_ordinals("ambiguous prefix", probe_5e_60, 2, "GPU-", 0, none);
    check_ordinals("no match", probe_5e_60, 2, "GPU-zz", 0, none);
    check_ordinals("lower prefix", probe_5e_60, 2, "gpu-7a5e", 0, none);
    check_ordinals("bare hex", probe_5e_60, 2, "7a5e", 0, none);
    check_ordinals("x", probe_5e_60, 2, "x", 0, none);
    check_ordinals("empty", probe_5e_60, 2, "", 0, none);
    check_ordinals("0,1,", probe_5e_60, 2, "0,1,", 2, unset);

    /* Probe order is not PCI order: the PCI index comes from the keys, not the
     * probe index. */
    {
        const uint64_t swapped[] = {0x000000600000ULL, 0x0000005e0000ULL};
        check_ordinals("probe 60 first", swapped, 2, nullptr, 2, reversed);
    }
}

static void check_attr(const mc_dev_info_t *dev, int attr, mc_status_t want_status,
                       int want_value) {
    int value = -1;
    mc_status_t st = mc__device_attribute(dev, attr, &value);

    EXPECT_MSG(st == want_status, "attr %d: status %d, want %d", attr, st, want_status);
    if (want_status == MC_OK) {
        EXPECT_MSG(value == want_value, "attr %d: %d, want %d", attr, value, want_value);
    }
}

static void test_attributes(void) {
    /* The A2 at 0000:5E:00.0: GA107, SM version 0x806, one GPC of five TPCs
     * with two SMs each. */
    mc_dev_info_t a2 = {
        .pci_domain = 0,
        .pci_bus = 0x5e,
        .pci_device = 0,
        .pci_function = 0,
        .sm_version = 0x806,
        .sm_per_tpc = 2,
        .tpc_count = 5,
    };

    check_attr(&a2, 75, MC_OK, 8);             /* COMPUTE_CAPABILITY_MAJOR */
    check_attr(&a2, 76, MC_OK, 6);             /* COMPUTE_CAPABILITY_MINOR */
    check_attr(&a2, 16, MC_OK, 10);            /* MULTIPROCESSOR_COUNT */
    check_attr(&a2, 33, MC_OK, 0x5e);          /* PCI_BUS_ID */
    check_attr(&a2, 34, MC_OK, 0);             /* PCI_DEVICE_ID */
    check_attr(&a2, 50, MC_OK, 0);             /* PCI_DOMAIN_ID */
    check_attr(&a2, 51, MC_OK, 32);            /* TEXTURE_PITCH_ALIGNMENT: measured on the A2 */
    check_attr(&a2, 83, MC_OK, 1);             /* MANAGED_MEMORY: measured on the A2 */
    check_attr(&a2, 1, MC_EUNSUPPORTED, 0);    /* MAX_THREADS_PER_BLOCK: not sourced */
    check_attr(&a2, 9999, MC_EUNSUPPORTED, 0); /* a number CUDA may define later */
    check_attr(&a2, 0, MC_EINVAL, 0);
    check_attr(&a2, -3, MC_EINVAL, 0);
}

int main(void) {
    test_ordinals();
    test_attributes();
    if (failures) {
        printf("%d device table check(s) failed\n", failures);
        return 1;
    }

    printf("device table: all checks passed\n");
    return 0;
}
