/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_va_pool_test — the Paper-F1 VA pool's lifetime and unmap rules.
 *
 * No GPU involved: the pool is plain anonymous memory, and what matters is
 * what /proc/self/maps shows after each step.
 *   - Freeing a slot must leave a PROT_NONE reservation, not a hole an
 *     unrelated mmap could land in.
 *   - The pool is reference-counted: it survives until the last
 *     mc__va_pool_fini, then is unmapped entirely.
 *   - A device-block window the kernel places starts on a 512 MiB boundary,
 *     as libcuda's do, and is reserved whole until released.
 */
#include "context/context.h"
#include "driver/rm.h"
#include "gpu/vaspace.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static int failures;

#define EXPECT(cond, msg)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                                   \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* Permissions of the mapping covering `va` ("---p", "rw-p", ...), or ""
 * when nothing is mapped there. */
static const char *perms_at(uintptr_t va) {
    static char perms[8];
    char line[512];
    FILE *f = fopen("/proc/self/maps", "r");

    perms[0] = '\0';
    while (f && fgets(line, sizeof(line), f)) {
        unsigned long lo;
        unsigned long hi;
        char p[8];
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, p) == 3 && va >= lo && va < hi) {
            strcpy(perms, p);
            break;
        }
    }

    if (f) {
        fclose(f);
    }

    return perms;
}

/* Contexts on different threads reserve VA and draw RM handles at once
 * (mc.h, "Threads"): every reservation and every handle must be distinct. */
enum {
    THREADS = 8,
    DRAWS = 64
};

struct draws {
    uintptr_t va[DRAWS];
    NvHandle handle[DRAWS * 16];
};

static void *draw(void *arg) {
    struct draws *d = arg;

    for (int i = 0; i < DRAWS; i++) {
        d->va[i] = (uintptr_t)mc__va_pool_reserve(MC_VA_POOL_ALIGN_BYTES, "thread");
        for (int k = 0; k < 16; k++) {
            d->handle[i * 16 + k] = mc__rm_new_handle();
        }
    }

    return nullptr;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

/* Released reservations come back, lowest fit first, merged with their
 * neighbours, and into the cursor at the top, as libcuda reuses a destroyed
 * context's addresses (libcuda-research init/ctx_reuse). */
static void test_reuse(void) {
    const NvU64 mib2 = 2ULL << 20;
    uint8_t *a;
    uint8_t *b;
    uint8_t *c;
    uint8_t *d;

    EXPECT(mc__va_pool_init(MC_VA_POOL_BYTES(1)) == 0, "pool for reuse");
    a = mc__va_pool_reserve(mib2, "a");
    b = mc__va_pool_reserve(3 * mib2, "b");
    c = mc__va_pool_reserve(mib2, "c");
    EXPECT(b == a + mib2 && c == b + 3 * mib2, "reservations follow each other");

    /* A hole is taken by what fits, from its start; a larger request goes on. */
    mc__va_pool_unmap(b, 3 * mib2);
    d = mc__va_pool_reserve(4 * mib2, "too big");
    EXPECT(d == c + mib2, "a request larger than the hole takes the cursor");
    mc__va_pool_unmap(d, 4 * mib2);
    EXPECT(mc__va_pool_reserve(1, "small") == b, "a smaller request takes the hole's start");
    EXPECT(mc__va_pool_reserve(mib2 + 1, "rest") == b + mib2, "the rest of the hole is next");

    /* Neighbouring holes merge; the top one moves the cursor back. */
    mc__va_pool_unmap(b, 1);
    mc__va_pool_unmap(b + mib2, mib2 + 1);
    mc__va_pool_unmap(a, mib2);
    EXPECT(mc__va_pool_reserve(4 * mib2, "merged") == a, "a, b and its rest merged");
    mc__va_pool_unmap(a, 4 * mib2);
    mc__va_pool_unmap(c, mib2);
    EXPECT(mc__va_pool_reserve(mib2, "top") == a, "everything back: the pool starts over");

    /* A second release of the same range is refused, not counted twice. */
    mc__va_pool_unmap(a, mib2);
    mc__va_pool_unmap(a, mib2);
    EXPECT(mc__va_pool_reserve(mib2, "once") == a, "the range comes back once");
    EXPECT(mc__va_pool_reserve(mib2, "next") == a + mib2, "and only once");
    mc__va_pool_fini();
}

/* With the hole table full, a release beside a hole still merges into it; one
 * that would need a new entry is refused, and so is one off the grid. */
static void test_full_table(void) {
    enum {
        N = 2 * 64 + 2
    };

    const NvU64 mib2 = 2ULL << 20;
    uint8_t *r[N];

    EXPECT(mc__va_pool_init(MC_VA_POOL_BYTES(1)) == 0, "pool for the full table");
    for (int i = 0; i < N; i++) {
        r[i] = mc__va_pool_reserve(mib2, "r");
    }

    mc__va_pool_unmap(r[128] + 4096, mib2); /* off the 2 MiB grid: refused */

    for (int i = 1; i < 128; i += 2) {
        mc__va_pool_unmap(r[i], mib2); /* 64 separate holes */
    }

    mc__va_pool_unmap(r[129], mib2); /* would be the 65th hole: refused */
    mc__va_pool_unmap(r[0], mib2);   /* right below hole r[1]: merges */
    EXPECT(mc__va_pool_reserve(2 * mib2, "merged down") == r[0], "r[0] merged with r[1]");
    for (int i = 3; i < 128; i += 2) {
        EXPECT(mc__va_pool_reserve(mib2, "drain") == r[i], "the 63 other holes, in order");
    }

    EXPECT(mc__va_pool_reserve(mib2, "cursor") == r[N - 1] + mib2,
           "r[129] was refused: the cursor is past it");
    mc__va_pool_fini();
}

static void test_threads(void) {
    static struct draws d[THREADS];
    static uint64_t vas[THREADS * DRAWS];
    static uint64_t handles[THREADS * DRAWS * 16];
    pthread_t t[THREADS];
    size_t nv = 0;
    size_t nh = 0;
    int dup = 0;

    EXPECT(mc__va_pool_init(MC_VA_POOL_BYTES(1)) == 0, "pool for the threaded draws");
    for (int i = 0; i < THREADS; i++) {
        pthread_create(&t[i], nullptr, draw, &d[i]);
    }

    for (int i = 0; i < THREADS; i++) {
        pthread_join(t[i], nullptr);
        for (int k = 0; k < DRAWS; k++) {
            vas[nv++] = d[i].va[k];
        }

        for (int k = 0; k < DRAWS * 16; k++) {
            handles[nh++] = d[i].handle[k];
        }
    }

    qsort(vas, nv, sizeof(vas[0]), cmp_u64);
    qsort(handles, nh, sizeof(handles[0]), cmp_u64);
    EXPECT(vas[0] != 0, "every threaded reservation succeeds");
    for (size_t i = 1; i < nv; i++) {
        dup += vas[i] < vas[i - 1] + MC_VA_POOL_ALIGN_BYTES;
    }

    EXPECT(dup == 0, "threaded reservations do not overlap");
    dup = 0;
    for (size_t i = 1; i < nh; i++) {
        dup += handles[i] == handles[i - 1];
    }

    EXPECT(dup == 0, "threaded RM handles are distinct");
    mc__va_pool_fini();
}

/* A stream alias that does not fit the full pool is a window of its own, outside the
 * pool, and mc__va_pool_unmap releases it with munmap, leaving the pool's range alone. */
static void test_alias_overflow(void) {
    const NvU64 pool = MC_VA_POOL_BYTES(1);
    const NvU64 alias_size = 4ULL << 30;
    void *filled;
    void *alias;
    void *second;

    EXPECT(mc__va_pool_init(pool) == 0, "pool for the alias overflow");
    filled = mc__va_pool_reserve(pool - MC_VA_POOL_ALIGN_BYTES, "filled");
    EXPECT(filled != nullptr, "the pool's range but its last 2 MiB");
    alias = mc__va_alias_reserve(alias_size, "overflow");
    EXPECT(alias != nullptr, "an alias past the full pool gets a window");
    EXPECT((uintptr_t)alias == 0x100000000ULL,
           "the first overflow slot (measured: libcuda's first overflow block)");
    EXPECT(strcmp(perms_at((uintptr_t)alias), "---p") == 0, "the window is PROT_NONE");
    second = mc__va_alias_reserve(alias_size, "overflow again");
    EXPECT((uintptr_t)second == 0x500000000ULL,
           "the second overflow slot, while the first is taken (measured)");
    mc__va_pool_unmap(second, alias_size);
    mc__va_pool_unmap(alias, alias_size);
    EXPECT(perms_at((uintptr_t)alias)[0] == '\0', "a released window is unmapped");
    EXPECT(strcmp(perms_at(MC_VA_POOL_BASE), "---p") == 0, "the pool is still reserved");
    alias = mc__va_alias_reserve(alias_size, "again");
    EXPECT((uintptr_t)alias == 0x100000000ULL, "a released overflow slot is free again");
    mc__va_pool_unmap(alias, alias_size);
    mc__va_pool_unmap(filled, pool - MC_VA_POOL_ALIGN_BYTES);
    mc__va_pool_fini();
}

int main(void) {
    const NvU64 size = 1 << 20;
    void *slot;

    EXPECT(mc__va_pool_init(MC_VA_POOL_BYTES(1)) == 0, "first mc__va_pool_init");
    EXPECT(mc__va_pool_init(MC_VA_POOL_BYTES(1)) == 0, "second mc__va_pool_init takes a reference");

    slot = mc__va_pool_reserve(size, "test");
    EXPECT(slot != nullptr, "mc__va_pool_reserve");
    if (slot == nullptr) {
        return 1;
    }

    /* Stand-in for the RM mapping an allocation places at its slot. */
    EXPECT(mmap(slot, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1,
                0) == slot,
           "map the slot");
    EXPECT(strcmp(perms_at((uintptr_t)slot), "rw-p") == 0, "slot is mapped");

    mc__va_pool_unmap(slot, size);
    EXPECT(strcmp(perms_at((uintptr_t)slot), "---p") == 0,
           "freed slot is a PROT_NONE reservation, not an unmapped gap");

    mc__va_pool_fini();
    EXPECT(strcmp(perms_at(MC_VA_POOL_BASE), "---p") == 0,
           "pool survives while a reference remains");

    mc__va_pool_fini();
    EXPECT(perms_at(MC_VA_POOL_BASE)[0] == '\0', "last mc__va_pool_fini unmaps the pool");

    EXPECT(mc__va_pool_init(MC_VA_POOL_BYTES(1)) == 0, "pool can be reserved again after release");
    EXPECT(mc__va_pool_reserve(size, "again") == (void *)(uintptr_t)MC_VA_POOL_BASE,
           "a fresh pool starts at its base");
    mc__va_pool_fini();

    /* libcuda's two alignments: 512 MiB with pageable access, 32 MiB without. */
    for (NvU64 align = 32ULL << 20; align <= 512ULL << 20; align *= 16) {
        NvU64 window = 2 * align;
        NvU64 base = mc__va_window_reserve(window, 0, align);
        EXPECT(base != 0, "mc__va_window_reserve");
        EXPECT(base % align == 0, "a kernel-placed window is aligned as asked");
        EXPECT(strcmp(perms_at(base), "---p") == 0, "the window's first page is reserved");
        EXPECT(strcmp(perms_at(base + window - 1), "---p") == 0,
               "the window's last page is reserved");
        mc__va_window_release(base, window);
        EXPECT(perms_at(base)[0] == '\0', "a released window is unmapped");
    }

    test_alias_overflow();
    test_reuse();
    test_full_table();
    test_threads();

    if (failures) {
        printf("%d VA pool check(s) failed\n", failures);
        return 1;
    }

    printf("PASS: VA pool lifetime and unmap rules\n");
    return 0;
}
