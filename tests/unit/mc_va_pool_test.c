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
 */
#include "internal/types.h"
#include "internal/vaspace.h"

#include <stdint.h>
#include <stdio.h>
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
        unsigned long lo, hi;
        char p[8];
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, p) == 3 && va >= lo && va < hi) {
            strcpy(perms, p);
            break;
        }
    }

    if (f)
        fclose(f);
    return perms;
}

int main(void) {
    const NvU64 size = 1 << 20;
    void *slot;

    EXPECT(mc__va_pool_init() == 0, "first mc__va_pool_init");
    EXPECT(mc__va_pool_init() == 0, "second mc__va_pool_init takes a reference");

    slot = mc__va_pool_reserve(size, "test");
    EXPECT(slot != nullptr, "mc__va_pool_reserve");
    if (slot == nullptr)
        return 1;

    /* Stand-in for the RM mapping an allocation places at its slot. */
    EXPECT(mmap(slot, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1,
                0) == slot,
           "map the slot");
    EXPECT(strcmp(perms_at((uintptr_t)slot), "rw-p") == 0, "slot is mapped");

    mc__va_pool_unmap(slot, size);
    EXPECT(strcmp(perms_at((uintptr_t)slot), "---p") == 0,
           "freed slot is a PROT_NONE reservation, not a hole");

    mc__va_pool_fini();
    EXPECT(strcmp(perms_at(MC_VA_POOL_BASE), "---p") == 0,
           "pool survives while a reference remains");

    mc__va_pool_fini();
    EXPECT(perms_at(MC_VA_POOL_BASE)[0] == '\0', "last mc__va_pool_fini unmaps the pool");

    EXPECT(mc__va_pool_init() == 0, "pool can be reserved again after release");
    EXPECT(mc__va_pool_reserve(size, "again") == (void *)(uintptr_t)MC_VA_POOL_BASE,
           "a fresh pool starts at its base");
    mc__va_pool_fini();

    if (failures) {
        printf("%d VA pool check(s) failed\n", failures);
        return 1;
    }

    printf("PASS: VA pool lifetime and unmap rules\n");
    return 0;
}
