/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_module_test — the cubin loader against damaged input, without a GPU.
 *
 * mc_module_load_data parses bytes the caller hands it, so every truncation
 * and a few thousand byte flips of a real cubin must come back as a status,
 * never a crash or an out-of-bounds read.  Built with ASan and UBSan, which
 * turn the second into a failure.  An image the parser accepts goes on to
 * allocate its code, which the wrapped ioctl refuses, so nothing reaches a
 * driver.
 *
 *     mc_module_test <cubin for sm_86> [<cubin for sm_90>]
 */
#include "context/context.h"
#include "gpu/process.h"
#include "module/cubin.h"

#include <mc/mc.h>

#include <elf.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int __wrap_ioctl(int fd, unsigned long request, ...);

int __wrap_ioctl(int fd, unsigned long request, ...) {
    (void)fd;
    (void)request;
    return -1;
}

/* Set every SHT_PROGBITS section's alignment, the kernels' among them. */
static void set_alignment(uint8_t *image, uint64_t align) {
    Elf64_Ehdr eh;
    Elf64_Shdr sh;
    uint16_t i;

    memcpy(&eh, image, sizeof(eh));
    for (i = 0; i < eh.e_shnum; i++) {
        memcpy(&sh, image + eh.e_shoff + (uint64_t)i * sizeof(sh), sizeof(sh));
        if (sh.sh_type != SHT_PROGBITS) {
            continue;
        }

        sh.sh_addralign = align;
        memcpy(image + eh.e_shoff + (uint64_t)i * sizeof(sh), &sh, sizeof(sh));
    }
}

/* Point every kernel parameter record of `kernel` at `offset`, far outside
 * its parameter block.  Records: u8 format, u8 attribute, u16 size, then for
 * EIATTR_KPARAM_INFO (0x17) u32 index, u16 ordinal, u16 offset, u32 flags. */
static int set_param_offset(uint8_t *image, const char *kernel, uint16_t offset) {
    Elf64_Ehdr eh;
    Elf64_Shdr sh;
    Elf64_Shdr strtab;
    char want[128];
    int patched = 0;
    uint16_t i;

    memcpy(&eh, image, sizeof(eh));
    memcpy(&strtab, image + eh.e_shoff + (uint64_t)eh.e_shstrndx * sizeof(sh), sizeof(sh));
    snprintf(want, sizeof(want), ".nv.info.%s", kernel);
    for (i = 0; i < eh.e_shnum; i++) {
        uint8_t *p;
        uint64_t at = 0;

        memcpy(&sh, image + eh.e_shoff + (uint64_t)i * sizeof(sh), sizeof(sh));
        if (strcmp((const char *)image + strtab.sh_offset + sh.sh_name, want) != 0) {
            continue;
        }

        p = image + sh.sh_offset;
        while (at + 4 <= sh.sh_size) {
            uint16_t n = 2;

            if (p[at] == 4) {
                memcpy(&n, p + at + 2, 2);
            }

            if (p[at] == 4 && p[at + 1] == 0x17 && n >= 12) {
                memcpy(p + at + 4 + 6, &offset, 2);
                patched++;
            }

            at += p[at] == 4 ? 4u + n : 4u;
        }
    }

    return patched;
}

static mc_status_t load(mc_ctx_t *ctx, const uint8_t *image, size_t len) {
    mc_module_t *m = nullptr;
    mc_status_t rc = mc_module_load_data(ctx, image, len, &m);
    EXPECT((rc == MC_OK) == (m != nullptr));
    EXPECT(mc_module_unload(m) == MC_OK);
    return rc;
}

/* The register count the parser gives kernel `name`, or 0. */
static uint32_t registers_of(const uint8_t *image, size_t len, unsigned sm, const char *name) {
    struct mc_cubin c = {};
    uint32_t n = 0;

    if (mc__cubin_parse(image, len, sm, &c) != MC_OK) {
        return 0;
    }

    for (uint32_t i = 0; i < c.nfunctions; i++) {
        if (strcmp(c.functions[i].name, name) == 0) {
            n = c.functions[i].registers;
        }
    }

    mc__cubin_free(&c);
    return n;
}

int main(int argc, char **argv) {
    mc__process_ready(); /* the contexts below are built by hand */
    static mc_ctx_t ctx;
    uint8_t *image;
    uint8_t *copy;
    size_t len;
    size_t i;
    long size;
    unsigned seed = 1;
    FILE *f;

    if (argc != 2 && argc != 3) {
        printf("usage: mc_module_test <sm_86 cubin> [<sm_90 cubin>]\n");
        return 2;
    }

    f = fopen(argv[1], "rb");
    if (f == nullptr) {
        return 2;
    }

    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    len = (size_t)size;
    image = malloc(len);
    copy = malloc(len);
    if (image == nullptr || copy == nullptr || fread(image, 1, len, f) != len) {
        return 2;
    }

    fclose(f);

    ctx.arch = &mc_arch_ampere_ga10x;
    ctx.features = MC_FEAT_BIT(MC_FEAT_KERNEL_LAUNCH);
    ctx.ctl_fd = ctx.dev_fd = ctx.uvm_fd = -1;

    /* The intact image parses and then fails to allocate: the refused
     * ioctl, not the parser, stops it. */
    EXPECT(load(&ctx, image, len) == MC_EALLOC);

    /* Hopper cannot run sm_86 SASS. */
    ctx.arch = &mc_arch_hopper;
    EXPECT(load(&ctx, image, len) == MC_EARCH);
    ctx.arch = &mc_arch_ampere_ga10x;

    for (i = 0; i < len; i++) {
        memcpy(copy, image, i);
        EXPECT(load(&ctx, copy, i) != MC_OK);
    }

    for (i = 0; i < 4000; i++) {
        memcpy(copy, image, len);
        seed = seed * 1103515245u + 12345u;
        copy[(seed >> 8) % len] ^= (uint8_t)(1u << (seed % 8));
        (void)load(&ctx, copy, len);
    }

    /* A parameter placed outside the kernel's parameter block would be
     * written past its constant-bank slot at launch. */
    memcpy(copy, image, len);
    EXPECT(set_param_offset(copy, "vec_add", 0xFFF0) > 0);
    EXPECT(load(&ctx, copy, len) == MC_EINVAL);

    /* An alignment that is not a power of two, or wraps the running code
     * offset, would place a kernel outside the staging buffer. */
    {
        const uint64_t bad[] = {384, (1ULL << 63) + 128, UINT64_MAX};

        for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            memcpy(copy, image, len);
            set_alignment(copy, bad[i]);
            EXPECT(load(&ctx, copy, len) == MC_EINVAL);
        }
    }

    free(copy);
    free(image);

    /* The sm_90 cubin, whose shared-memory kernel carries an empty relocation
     * section, parses for Hopper. */
    if (argc == 3) {
        f = fopen(argv[2], "rb");
        if (f == nullptr) {
            return 2;
        }

        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        len = (size_t)size;
        image = malloc(len);
        if (image == nullptr || fread(image, 1, len, f) != len) {
            return 2;
        }

        fclose(f);
        ctx.arch = &mc_arch_hopper;
        EXPECT(load(&ctx, image, len) == MC_EALLOC);

        /* Its register counts come from EIATTR_REGCOUNT: sh_info has none
         * (cuobjdump -res-usage: vec_add REG:12). */
        EXPECT(registers_of(image, len, 90, "vec_add") == 12);

        free(image);
    }

    if (failures != 0) {
        printf("%d module check(s) failed\n", failures);
        return 1;
    }

    printf("PASS: cubin loader on %zu truncations, 4000 bit flips and 3 bad alignments\n", len);
    return 0;
}
