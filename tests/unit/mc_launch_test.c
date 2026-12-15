/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_launch_test — shared-memory carve-out selection, without a GPU.
 *
 * The expected values are worked by hand from Mesa NVK's
 * gv100_get_hw_smem_sizes (nak/qmd.rs) on each backend's table: the
 * encoding of a k KiB carve-out is k / 4 + 1, so 0 KiB is 1, 8 is 3, 16 is
 * 5, 32 is 9, 64 is 17, 100 is 26, 164 is 42 and 228 is 58.
 */
#include "hal/arch.h"
#include "hal/launch.h"

#include <stdio.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static struct mc_launch_desc launch(uint32_t shared, uint32_t threads) {
    struct mc_launch_desc l = {.block = {threads, 1, 1}, .shared_bytes = shared};
    return l;
}

int main(void) {
    struct mc_launch_desc l;

    /* GA10x: 48 warps, carve-outs 0..100 KiB. */
    l = launch(0, 256);
    EXPECT(mc__smem_config(&mc_arch_ampere_ga10x.sm, &l));
    EXPECT(l.smem_config_min == 1 && l.smem_config_target == 1 && l.smem_config_max == 26);

    /* 1 KiB blocks of 256 threads: 6 fit by warps, 6 KiB -> the 8 KiB
     * carve-out; one alone fits the same. */
    l = launch(1024, 256);
    EXPECT(mc__smem_config(&mc_arch_ampere_ga10x.sm, &l));
    EXPECT(l.shared_bytes == 1024);
    EXPECT(l.smem_config_min == 3 && l.smem_config_target == 3 && l.smem_config_max == 26);

    /* 20 KiB blocks of 128 threads: 12 fit by warps but only 5 by memory,
     * 100 KiB; one alone needs 32. */
    l = launch(20 * 1024, 128);
    EXPECT(mc__smem_config(&mc_arch_ampere_ga10x.sm, &l));
    EXPECT(l.smem_config_min == 9 && l.smem_config_target == 26);

    /* Rounded up to 256 bytes, as the QMD field is. */
    l = launch(100, 32);
    EXPECT(mc__smem_config(&mc_arch_ampere_ga10x.sm, &l));
    EXPECT(l.shared_bytes == 256);

    /* More than the largest carve-out, or more warps than an SM holds. */
    l = launch(101 * 1024, 32);
    EXPECT(!mc__smem_config(&mc_arch_ampere_ga10x.sm, &l));
    l = launch(0, 49 * 32);
    EXPECT(!mc__smem_config(&mc_arch_ampere_ga10x.sm, &l));

    /* A request that would wrap when rounded up to 256 bytes. */
    l = launch(0xFFFFFF01u, 32);
    EXPECT(!mc__smem_config(&mc_arch_ampere_ga10x.sm, &l));

    /* Hopper reaches 228 KiB and A100 164. */
    l = launch(160 * 1024, 1024);
    EXPECT(mc__smem_config(&mc_arch_hopper.sm, &l));
    EXPECT(l.smem_config_min == 42 && l.smem_config_max == 58);
    l = launch(160 * 1024, 1024);
    EXPECT(mc__smem_config(&mc_arch_ampere.sm, &l));
    EXPECT(l.smem_config_max == 42);

    if (failures != 0) {
        printf("%d launch check(s) failed\n", failures);
        return 1;
    }

    printf("PASS: shared-memory carve-outs\n");
    return 0;
}
