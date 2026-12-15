/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * hal/launch.c — shared-memory carve-out selection for a kernel launch.
 *
 * A port of Mesa NVK's gv100_get_hw_smem_sizes and gv100_pick_smem_size_kb
 * (src/nouveau/compiler/nak/qmd.rs), which every QMD version from Volta's
 * on fills the same way: MIN is the smallest carve-out one block fits in,
 * TARGET the smallest that fits as many blocks as the SM can hold warps
 * for, MAX the largest the SM has.  The hardware encoding of a carve-out of
 * k KiB is k / 4 + 1 (gv100_smem_size_to_hw).
 */

#include "hal/launch.h"

#include "hal/arch.h"

#include <stdint.h>

static uint16_t smem_to_hw(uint16_t kb) {
    return (uint16_t)(kb / 4 + 1);
}

/* The smallest carve-out holding `blocks` blocks of `bytes` each, capped at
 * as many as the largest carve-out holds. */
static uint16_t pick_smem_kb(const struct mc_arch_sm *sm, uint32_t bytes, uint32_t blocks) {
    uint16_t highest = sm->smem_kb[sm->smem_count - 1];
    uint32_t fit = (uint32_t)highest * 1024 / (bytes > 0 ? bytes : 1);
    int i;

    if (blocks > fit) {
        blocks = fit;
    }

    for (i = 0; i < sm->smem_count; i++) {
        if ((uint32_t)sm->smem_kb[i] * 1024 >= bytes * blocks) {
            return sm->smem_kb[i];
        }
    }

    return highest;
}

bool mc__smem_config(const struct mc_arch_sm *sm, struct mc_launch_desc *launch) {
    uint32_t threads = launch->block[0] * launch->block[1] * launch->block[2];
    uint32_t warps = (threads + 31) / 32;
    uint32_t bytes;

    if (sm->smem_count == 0 || warps == 0 || warps > sm->max_warps) {
        return false;
    }

    /* Checked before rounding, which could otherwise wrap a huge request. */
    if (launch->shared_bytes > (uint32_t)sm->smem_kb[sm->smem_count - 1] * 1024) {
        return false;
    }

    bytes = (launch->shared_bytes + 0xFFu) & ~0xFFu;

    launch->shared_bytes = bytes;
    launch->smem_config_min = smem_to_hw(pick_smem_kb(sm, bytes, 1));
    launch->smem_config_target = smem_to_hw(pick_smem_kb(sm, bytes, sm->max_warps / warps));
    launch->smem_config_max = smem_to_hw(sm->smem_kb[sm->smem_count - 1]);
    return true;
}
