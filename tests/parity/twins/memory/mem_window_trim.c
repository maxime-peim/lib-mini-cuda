/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_window_trim.c — libcuda-research's probes/memory/mem_window_trim.c
 * against libmc: the device-block window reservation moved one page above a
 * 512 MiB boundary, then onto one, and the munmaps that trim it.
 *
 *   cuMemAlloc  ->  mc_malloc_device
 *
 * The probe interposes mmap and munmap; here the tracer's hooks do
 * (interpose_hook.h).  Lengths are printed relative to the reservation.
 */
#define _GNU_SOURCE

#include "interpose_hook.h"
#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>

#define MIB(n) ((size_t)(n) << 20)
#define SPAN ((size_t)0x3ffff000)
#define ALIGN MIB(512)

static int armed;
static uintptr_t placed;
static size_t trims[8][2];
static int ntrims;

static void *place(void *addr, size_t len, int prot, int flags, int fd, off_t off,
                   parity_mmap_fn *real) {
    if (armed && addr == nullptr && len == SPAN && prot == PROT_NONE) {
        size_t at = (size_t)armed - 1;
        void *probe = real(nullptr, 3 * ALIGN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uintptr_t boundary;

        armed = 0;
        if (probe != MAP_FAILED) {
            boundary = ((uintptr_t)probe + ALIGN - 1) & ~(uintptr_t)(ALIGN - 1);
            munmap(probe, 3 * ALIGN);
            void *got =
                real((void *)(boundary + at), len, prot, flags | MAP_FIXED_NOREPLACE, fd, off);
            if (got != MAP_FAILED) {
                placed = (uintptr_t)got;
                ntrims = 0;
                return got;
            }
        }

        fprintf(stderr, "mem_window_trim: could not place the reservation\n");
        exit(1);
    }

    return real(addr, len, prot, flags, fd, off);
}

static void seen(void *addr, size_t len) {
    if (placed && (uintptr_t)addr >= placed && (uintptr_t)addr <= placed + SPAN && ntrims < 8) {
        trims[ntrims][0] = (uintptr_t)addr - placed;
        trims[ntrims][1] = len;
        ntrims++;
    }
}

static void window(mc_ctx_t *ctx, const char *result, size_t at) {
    void *p;
    char trimmed[256];
    int n = 0;

    armed = (int)at + 1;
    for (int i = 0; i < 4096 && armed; i++) {
        PARITY_CHECK(mc_malloc_device(ctx, MIB(2), &p) == MC_OK);
    }

    PARITY_CHECK(armed == 0);
    for (int i = 0; i < ntrims; i++) {
        n += snprintf(trimmed + n, sizeof(trimmed) - (size_t)n, "%s+%#zx:%#zx", i ? " " : "",
                      trims[i][0], trims[i][1]);
    }

    PARITY_RESULT(result, "%s", ntrims ? trimmed : "none");
    placed = 0;
}

int main(void) {
    mc_ctx_t *ctx;

    parity_mmap_hook = place;
    parity_munmap_seen = seen;
    PARITY_CHECK(mc_init(&ctx) == MC_OK);

    window(ctx, "cuMemAlloc/window/tail-zero/munmaps", 4096);
    window(ctx, "cuMemAlloc/window/head-zero/munmaps", 0);
    return 0;
}
