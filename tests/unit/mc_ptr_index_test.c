/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_ptr_index_test — the process's pointer index: an allocation is
 * found from its base and from inside it, with its owner, table slot, size and
 * GPU VA, across granules too; a free forgets
 * one allocation and a context's teardown forgets all of its own; and lookups
 * on other threads, taking no lock, see only whole allocations while one
 * thread adds and frees.  No GPU.
 */

#include "context/context.h"
#include "memory/alloc.h"
#include "memory/ptr_index.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

static int failures;

#define EXPECT(cond, msg)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                                   \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define MIB(n) ((NvU64)(n) << 20)

static mc_alloc_t table0[8];
static mc_alloc_t table1[8];
static mc_ctx_t ctx0 = {.allocs = table0, .alloc_len = 8, .alloc_cap = 8};
static mc_ctx_t ctx1 = {.allocs = table1, .alloc_len = 8, .alloc_cap = 8};

static mc_alloc_t *fill(mc_alloc_t *slot, NvU64 base, NvU64 size) {
    *slot = (mc_alloc_t){.ptr = (void *)(uintptr_t)base, .gpu_va = base, .size = size};
    return slot;
}

static const void *at(NvU64 p) {
    return (const void *)(uintptr_t)p;
}

static void test_lookups(void) {
    mc_ptr_entry_t e;
    NvU64 off = 0;

    /* A piece inside a 2 MiB granule, one over three granules from mid-granule,
     * a whole-granule one, another context's, and a carrier one. */
    mc__ptr_index_add(&ctx0, fill(&table0[2], 0x10000200ULL, 0x400));
    mc__ptr_index_add(&ctx0, fill(&table0[5], 0x20100000ULL, MIB(4)));
    mc__ptr_index_add(&ctx1, fill(&table1[1], 0x30000000ULL, MIB(2)));
    mc__ptr_index_add(&ctx1, fill(&table1[3], 0x10000600ULL, 0x200));

    EXPECT(mc__ptr_index_find(at(0x10000200ULL + 0x3ff), &e, &off) && e.ctx == &ctx0 &&
               e.slot == 2 && e.base == 0x10000200ULL && e.size == 0x400 && off == 0x3ff,
           "a piece's last byte finds it, its owner and its slot");
    EXPECT(mc__ptr_index_find(at(0x10000600ULL), &e, &off) && e.ctx == &ctx1 && e.slot == 3,
           "the next unit is the other context's piece");
    EXPECT(!mc__ptr_index_find(at(0x10000000ULL), &e, &off), "the unit before is no one's");
    EXPECT(mc__ptr_index_find(at(0x20100000ULL + MIB(3)), &e, &off) && e.slot == 5 &&
               off == MIB(3) && e.gpu_va == 0x20100000ULL,
           "a pointer three granules into a large allocation finds it");
    EXPECT(!mc__ptr_index_find(at(0x20100000ULL + MIB(4)), &e, &off),
           "the byte after it is no one's, though in a granule it touches");
    EXPECT(mc__ptr_index_find(at(0x30000000ULL + MIB(2) - 1), &e, &off) && e.ctx == &ctx1,
           "a whole-granule allocation is found to its last byte");
    EXPECT(!mc__ptr_index_find(at(1ULL << 50), &e, &off), "an address past 48 bits is no one's");

    mc__ptr_index_remove(at(0x10000600ULL));
    EXPECT(!mc__ptr_index_find(at(0x10000600ULL), &e, &off) &&
               mc__ptr_index_find(at(0x10000200ULL), &e, &off),
           "a free forgets that allocation only");
    mc__ptr_index_remove(at(0x20100000ULL + 0x200));
    EXPECT(mc__ptr_index_find(at(0x20100000ULL), &e, &off),
           "a free names an allocation by its base, not an interior pointer");
    mc__ptr_index_drop(&ctx0);
    EXPECT(!mc__ptr_index_find(at(0x10000200ULL), &e, &off) &&
               !mc__ptr_index_find(at(0x20100000ULL + MIB(1)), &e, &off),
           "a context's teardown forgets its allocations");
    EXPECT(mc__ptr_index_find(at(0x30000000ULL), &e, &off) && e.ctx == &ctx1,
           "and keeps the other context's");
    mc__ptr_index_drop(&ctx1);

    /* The same base indexed twice (an imported pointer imported again): the
     * older record's release must not clear the newer one's units. */
    mc__ptr_index_add(&ctx0, fill(&table0[0], 0x60000000ULL, 0x200));
    mc__ptr_index_add(&ctx1, fill(&table1[0], 0x60000000ULL, 0x200));
    mc__ptr_index_drop(&ctx0);
    EXPECT(mc__ptr_index_find(at(0x60000000ULL), &e, &off) && e.ctx == &ctx1,
           "dropping the older owner keeps the newer one's entry");
    mc__ptr_index_drop(&ctx1);
}

/* One writer adds and frees allocations of known shape while readers look
 * them up: a reader must see an allocation whole or not at all. */
#define STRESS_BASE 0x50000000ULL
#define STRESS_ROUNDS 20000

static atomic_bool stop;
static atomic_int torn;

static void *reader(void *arg) {
    mc_ptr_entry_t e;
    NvU64 off;
    unsigned k = (unsigned)(uintptr_t)arg;

    while (!atomic_load(&stop)) {
        NvU64 p = STRESS_BASE + (NvU64)(k++ % 8) * MIB(1) + 0x100;

        /* Allocation i is at STRESS_BASE + i MiB, 1 MiB long, slot i. */
        if (mc__ptr_index_find(at(p), &e, &off) &&
            (e.base != STRESS_BASE + (NvU64)e.slot * MIB(1) || e.size != MIB(1) ||
             e.base + off != p)) {
            atomic_fetch_add(&torn, 1);
        }
    }

    return nullptr;
}

static void test_concurrent(void) {
    pthread_t t[3];

    for (int i = 0; i < 3; i++) {
        pthread_create(&t[i], nullptr, reader, (void *)(uintptr_t)i);
    }

    for (int round = 0; round < STRESS_ROUNDS; round++) {
        int i = round % 8;

        mc__ptr_index_add(&ctx0, fill(&table0[i], STRESS_BASE + (NvU64)i * MIB(1), MIB(1)));
        if (round >= 4) {
            mc__ptr_index_remove(at(STRESS_BASE + (NvU64)((round - 4) % 8) * MIB(1)));
        }
    }

    atomic_store(&stop, true);
    for (int i = 0; i < 3; i++) {
        pthread_join(t[i], nullptr);
    }

    EXPECT(atomic_load(&torn) == 0, "no reader saw a half-written allocation");
    mc__ptr_index_drop(&ctx0);
}

int main(void) {
    test_lookups();
    test_concurrent();

    if (failures == 0) {
        printf("mc_ptr_index_test: ok\n");
    }

    return failures == 0 ? 0 : 1;
}
