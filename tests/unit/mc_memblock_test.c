/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_memblock_test — mc__memblock_bytes reads the host's memory block size
 * as the kernel publishes it (hex text), as libcuda reads it for SYS_PARAMS:
 * the H100 VM's 1 GiB and the A2 box's 2 GiB, and 0 when the file is missing
 * or empty.  No GPU, no library sources: the reader is in base/page.h.
 */

#include "base/page.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* The block size read from a file holding `text`. */
static uint64_t read_text(const char *text) {
    char path[] = "/tmp/mc_memblock_XXXXXX";
    int fd = mkstemp(path);
    uint64_t bytes;

    if (fd < 0) {
        failures++;
        return 0;
    }

    FILE *f = fdopen(fd, "w");
    fputs(text, f);
    fclose(f);
    bytes = mc__memblock_bytes(path);
    unlink(path);
    return bytes;
}

int main(void) {
    EXPECT(read_text("40000000\n") == 0x40000000ULL); /* the H100 VM */
    EXPECT(read_text("80000000\n") == 0x80000000ULL); /* the A2 box */
    EXPECT(read_text("") == 0);
    EXPECT(mc__memblock_bytes("/nonexistent/block_size_bytes") == 0);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    printf("PASS: the memory block size as the kernel publishes it\n");
    return 0;
}
