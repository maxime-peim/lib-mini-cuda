/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * base/page.h — the host page size and power-of-two alignment, the two
 * computations the allocation and mapping paths repeat.  Both sides of a
 * mapping must agree on the page, so they all come from here.
 */
#ifndef MC_BASE_PAGE_H
#define MC_BASE_PAGE_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* The host page size, as sysconf reports it; 4 KiB if it reports nothing. */
static inline uint64_t mc__page_bytes(void) {
    long page = sysconf(_SC_PAGESIZE);

    return page > 0 ? (uint64_t)page : 4096;
}

/* Where the kernel publishes the host's memory block size, in hex. */
#define MC_MEMBLOCK_PATH "/sys/devices/system/memory/block_size_bytes"

/* The host's memory block size, read from `path` (MC_MEMBLOCK_PATH outside
 * tests), as libcuda reads it for SYS_PARAMS: strace on the H100 shows the
 * open and the read (libcuda-research cards/init/cuInit.md).  It is the
 * host's, not a constant: 2 GiB on the A2 box, 1 GiB on the H100 VM, and
 * the driver refuses a second, different value.  0 when the file cannot be
 * read (kernels without memory hotplug, gVisor's sysfs), when libcuda sends
 * no SYS_PARAMS at all (the cuInit card). */
static inline uint64_t mc__memblock_bytes(const char *path) {
    char text[32] = {};
    FILE *f = fopen(path, "r");

    if (f == nullptr) {
        return 0;
    }

    if (fgets(text, sizeof(text), f) == nullptr) {
        text[0] = '\0';
    }

    fclose(f);
    return strtoull(text, nullptr, 16);
}

/* `n` rounded up to a multiple of `align`, a power of two.  It does not check
 * for overflow: a caller given an `n` near UINT64_MAX checks it first. */
static inline uint64_t mc__align_up(uint64_t n, uint64_t align) {
    return (n + align - 1) & ~(align - 1);
}

/* `n` rounded down to a multiple of `align`, a power of two. */
static inline uint64_t mc__align_down(uint64_t n, uint64_t align) {
    return n & ~(align - 1);
}

#endif /* MC_BASE_PAGE_H */
