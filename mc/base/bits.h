/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * base/bits.h — first-fit runs over a bitmap, one bit per unit, the
 * placement the blocks (memory/block.c) and the stream-ordered pool
 * (memory/pool/mempool.c and stream/pool.c) both use.  A set bit is a unit in use.
 */
#ifndef MC_BASE_BITS_H
#define MC_BASE_BITS_H

#include <stdint.h>

/* The lowest index of a run of `count` clear bits among the first `nbits` bits
 * of `bits`, first fit; -1 when there is no such run or `count` is 0. */
static inline int64_t mc__bits_find_run(const uint64_t *bits, uint32_t nbits, uint32_t count) {
    uint32_t start = 0;
    uint32_t run = 0;

    if (count == 0 || count > nbits) {
        return -1;
    }

    for (uint32_t i = 0; i < nbits; i++) {
        if ((bits[i / 64] >> (i % 64)) & 1) {
            run = 0;
            start = i + 1;
            continue;
        }

        run++;
        if (run == count) {
            return start;
        }
    }

    return -1;
}

/* Set the `count` bits from `first`. */
static inline void mc__bits_set_run(uint64_t *bits, uint32_t first, uint32_t count) {
    for (uint32_t i = first; i < first + count; i++) {
        bits[i / 64] |= 1ULL << (i % 64);
    }
}

/* Clear the `count` bits from `first`. */
static inline void mc__bits_clear_run(uint64_t *bits, uint32_t first, uint32_t count) {
    for (uint32_t i = first; i < first + count; i++) {
        bits[i / 64] &= ~(1ULL << (i % 64));
    }
}

#endif /* MC_BASE_BITS_H */
