/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * module/cubin.c — the cubin reader.  A cubin is an ELF whose sections carry
 * everything a launch needs, per kernel <name>:
 *
 *   .text.<name>           the SASS; sh_info's top byte is the register
 *                          count, its low 24 bits the kernel's symbol
 *   .nv.shared.<name>      NOBITS, sized to the static shared memory
 *   .nv.constant0.<name>   constant bank 0's image, sized to the bank
 *   .nv.info.<name>        attribute records (below)
 *
 * and a module-wide .nv.info with per-symbol frame sizes.  e_flags bits
 * 15:8 hold the SM version.  The record format and attribute numbers were
 * read off nvcc 13.2 output against cuobjdump -elf, which names them:
 *
 *   record: u8 format, u8 attribute, then for format 4 (EIFMT_SVAL) a u16
 *   size and that many bytes, otherwise a 2-byte value.
 *
 *   0x0a EIATTR_PARAM_CBANK    u32 bank symbol, u16 offset, u16 size
 *   0x17 EIATTR_KPARAM_INFO    u32 index, u16 ordinal, u16 offset,
 *                              u32 flags with the size in bits 31:18
 *   0x4c EIATTR_NUM_BARRIERS   u8 count
 *   0x11 EIATTR_FRAME_SIZE     u32 symbol, u32 bytes   (module .nv.info)
 *   0x12 EIATTR_MIN_STACK_SIZE u32 symbol, u32 bytes   (module .nv.info)
 *   0x2f EIATTR_REGCOUNT       u32 symbol, u32 count   (module .nv.info)
 *
 * A kernel's register count is EIATTR_REGCOUNT; the .text section's sh_info
 * also carries it in bits 31:24 on sm_8x cubins, but not on sm_90 ones from
 * CUDA 13, where those bits are 0 (and a QMD with no registers fails
 * Hopper's SKEDCHECK06_REGISTER_COUNT).
 *
 * Constant bank 0 starts with the driver's own values, at the same offsets
 * on every SM from sm_80 to sm_90 (cuobjdump of kernels reading them):
 * blockDim at 0x0, gridDim at 0xc, the stack pointer at 0x28.  The
 * parameters follow at EIATTR_PARAM_CBANK's offset, 0x160 on sm_8x and
 * 0x210 on sm_90, preceded by a global memory descriptor that, left zero,
 * selects raw VAs (experimental/cbuf.c).
 *
 * Declared in module/cubin.h.  Nothing here touches the device.
 */

#include "module/cubin.h"

#include "base/log.h"
#include "channel/channel.h"

#include <mc/mc.h>

#include <elf.h>
#include <stdckdint.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define EM_CUDA_MACHINE 190
#define ATTR_PARAM_CBANK 0x0a
#define ATTR_FRAME_SIZE 0x11
#define ATTR_MIN_STACK_SIZE 0x12
#define ATTR_KPARAM_INFO 0x17
#define ATTR_REGCOUNT 0x2f
#define ATTR_NUM_BARRIERS 0x4c
#define FMT_SVAL 4

#define TEXT_PREFIX ".text."
#define SHARED_PREFIX ".nv.shared."
#define CB0_PREFIX ".nv.constant0."
#define INFO_PREFIX ".nv.info."

/* Kernel code starts on a 128-byte boundary at least, as the hardware fetches it. */
#define CODE_ALIGN 128u

/* A parsed ELF, with every section header bounds-checked once. */
struct mc_elf {
    const uint8_t *data;
    size_t len;
    const Elf64_Shdr *sh;
    uint32_t nsh;
    const char *shstr;
    size_t shstr_len;
};

static bool in_bounds(const struct mc_elf *e, uint64_t off, uint64_t size) {
    uint64_t end;

    if (ckd_add(&end, off, size)) {
        return false;
    }

    return end <= e->len;
}

static const char *section_name(const struct mc_elf *e, const Elf64_Shdr *s) {
    if (s->sh_name >= e->shstr_len ||
        memchr(e->shstr + s->sh_name, 0, e->shstr_len - s->sh_name) == nullptr) {
        return "";
    }

    return e->shstr + s->sh_name;
}

static bool starts_with(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool is_text(const char *name, const Elf64_Shdr *s) {
    return starts_with(name, TEXT_PREFIX) && s->sh_type == SHT_PROGBITS;
}

static const uint8_t *section_data(const struct mc_elf *e, const Elf64_Shdr *s) {
    return e->data + s->sh_offset;
}

static const Elf64_Shdr *find_section(const struct mc_elf *e, const char *prefix,
                                      const char *name) {
    uint32_t i;

    for (i = 0; i < e->nsh; i++) {
        const char *n = section_name(e, &e->sh[i]);

        if (starts_with(n, prefix) && strcmp(n + strlen(prefix), name) == 0) {
            return &e->sh[i];
        }
    }

    return nullptr;
}

static mc_status_t elf_open(struct mc_elf *e, const void *image, size_t len) {
    const Elf64_Ehdr *eh = image;
    uint32_t i;

    e->data = image;
    e->len = len;
    if (len < sizeof(*eh) || memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 ||
        eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_machine != EM_CUDA_MACHINE) {
        MC_WARN_LOG("mc_module_load_data: not a 64-bit CUDA ELF (a cubin from nvcc -cubin)");
        return MC_EINVAL;
    }

    if (eh->e_shentsize != sizeof(Elf64_Shdr) || eh->e_shnum == 0 ||
        !in_bounds(e, eh->e_shoff, (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr)) ||
        eh->e_shstrndx >= eh->e_shnum) {
        return MC_EINVAL;
    }

    e->sh = (const Elf64_Shdr *)(e->data + eh->e_shoff);
    e->nsh = eh->e_shnum;
    for (i = 0; i < e->nsh; i++) {
        if (e->sh[i].sh_type != SHT_NOBITS && !in_bounds(e, e->sh[i].sh_offset, e->sh[i].sh_size)) {
            return MC_EINVAL;
        }
    }

    e->shstr = (const char *)section_data(e, &e->sh[eh->e_shstrndx]);
    e->shstr_len = e->sh[eh->e_shstrndx].sh_size;
    return MC_OK;
}

/* Walk one .nv.info section's records, handing each to `fn`. */
static bool for_each_attr(const uint8_t *p, uint64_t len,
                          bool (*fn)(uint8_t attr, const uint8_t *v, uint16_t n, void *arg),
                          void *arg) {
    uint64_t i = 0;

    while (i + 4 <= len) {
        uint8_t fmt = p[i];
        uint8_t attr = p[i + 1];
        uint16_t n = 2;
        const uint8_t *v = p + i + 2;

        if (fmt == FMT_SVAL) {
            memcpy(&n, p + i + 2, 2);
            v = p + i + 4;
            if (n > len - i - 4) {
                return false;
            }

            i += 4 + n;
        } else {
            i += 4;
        }

        if (!fn(attr, v, n, arg)) {
            return false;
        }
    }

    return true;
}

static uint32_t rd32(const uint8_t *p) {
    uint32_t v;

    memcpy(&v, p, 4);
    return v;
}

static uint16_t rd16(const uint8_t *p) {
    uint16_t v;

    memcpy(&v, p, 2);
    return v;
}

static bool function_attr(uint8_t attr, const uint8_t *v, uint16_t n, void *arg) {
    struct mc_function *f = arg;

    if (attr == ATTR_PARAM_CBANK && n >= 8) {
        f->param_base = rd16(v + 4);
        f->param_bytes = rd16(v + 6);
    } else if (attr == ATTR_KPARAM_INFO && n >= 12) {
        uint16_t ordinal = rd16(v + 4);

        if (ordinal >= MC_CUBIN_MAX_PARAMS) {
            return false;
        }

        f->params[ordinal].offset = rd16(v + 6);
        f->params[ordinal].size = (uint16_t)(rd32(v + 8) >> 18);
        if (ordinal + 1u > f->nparams) {
            f->nparams = ordinal + 1u;
        }
    } else if (attr == ATTR_NUM_BARRIERS) {
        f->barriers = v[0];
    }

    return true;
}

/* Every parameter present and inside the parameter block, which itself lies
 * inside constant bank 0: the launch path's fill_cb0 writes each one at its
 * offset. */
static bool params_valid(const struct mc_function *f) {
    uint32_t i;

    if (f->param_base + f->param_bytes > f->cb0_bytes) {
        return false;
    }

    for (i = 0; i < f->nparams; i++) {
        if (f->params[i].size == 0 ||
            (uint32_t)f->params[i].offset + f->params[i].size > f->param_bytes) {
            return false;
        }
    }

    return true;
}

/* Module-wide .nv.info: register counts, frame and stack sizes per symbol. */
static bool module_attr(uint8_t attr, const uint8_t *v, uint16_t n, void *arg) {
    struct mc_cubin *c = arg;
    uint32_t i;

    if (attr == ATTR_REGCOUNT && n >= 8) {
        for (i = 0; i < c->nfunctions; i++) {
            if (c->functions[i].symbol == rd32(v)) {
                c->functions[i].registers = rd32(v + 4);
            }
        }
    }

    if ((attr == ATTR_FRAME_SIZE || attr == ATTR_MIN_STACK_SIZE) && n >= 8) {
        for (i = 0; i < c->nfunctions; i++) {
            if (c->functions[i].symbol == rd32(v) && rd32(v + 4) > c->functions[i].local_bytes) {
                c->functions[i].local_bytes = rd32(v + 4);
            }
        }
    }

    return true;
}

/* Sections that would need relocating or allocating, which this loader does
 * not do yet.  An empty relocation section needs nothing: nvcc emits one for
 * an sm_90 kernel that uses shared memory (.rela.text.block_sum). */
static bool unsupported_section(const char *n, const Elf64_Shdr *s) {
    if ((s->sh_type == SHT_REL || s->sh_type == SHT_RELA) && s->sh_size != 0 &&
        strstr(n, ".text") != nullptr) {
        return true;
    }

    if (starts_with(n, ".nv.global")) {
        return true;
    }

    return starts_with(n, ".nv.constant") && !starts_with(n, CB0_PREFIX);
}

/* Fill each kernel from its sections, and record the code allocation's size.
 *
 * Every .text section is a kernel, in section order, so the k-th .text section
 * is functions[k]: the count fixes the table's size, and the walk that fills
 * it visits the same sections in the same order. */
static mc_status_t parse_functions(const struct mc_elf *e, struct mc_cubin *c) {
    uint32_t i;
    uint32_t k = 0;

    for (i = 0; i < e->nsh; i++) {
        const char *n = section_name(e, &e->sh[i]);

        if (is_text(n, &e->sh[i])) {
            c->nfunctions++;
        }

        if (unsupported_section(n, &e->sh[i])) {
            MC_WARN_LOG("mc_module_load_data: section %s needs relocation or variables, "
                        "which are not supported yet",
                        n);
            return MC_EUNSUPPORTED;
        }
    }

    c->functions = calloc(c->nfunctions ? c->nfunctions : 1, sizeof(*c->functions));
    c->strtab = malloc(e->shstr_len + 1);
    if (c->functions == nullptr || c->strtab == nullptr) {
        return MC_EALLOC;
    }

    memcpy(c->strtab, e->shstr, e->shstr_len);
    c->strtab[e->shstr_len] = 0;

    for (i = 0; i < e->nsh; i++) {
        const Elf64_Shdr *text = &e->sh[i];
        const char *n = section_name(e, text);
        const Elf64_Shdr *s;
        struct mc_function *f;
        uint64_t align;

        if (!is_text(n, text)) {
            continue;
        }

        f = &c->functions[k++];
        f->name = c->strtab + (n - e->shstr) + strlen(TEXT_PREFIX);
        f->code = section_data(e, text);
        f->code_bytes = text->sh_size;
        f->registers = (uint32_t)(text->sh_info >> 24);
        f->symbol = (uint32_t)(text->sh_info & 0xFFFFFFu);
        align = text->sh_addralign > CODE_ALIGN ? text->sh_addralign : CODE_ALIGN;
        if ((align & (align - 1)) != 0 || ckd_add(&c->code_bytes, c->code_bytes, align - 1)) {
            return MC_EINVAL;
        }

        c->code_bytes &= ~(align - 1);
        f->code_offset = c->code_bytes;
        if (ckd_add(&c->code_bytes, c->code_bytes, text->sh_size)) {
            return MC_EINVAL;
        }

        s = find_section(e, SHARED_PREFIX, f->name);
        if (s != nullptr && s->sh_size > UINT32_MAX) {
            return MC_EINVAL;
        }

        f->static_shared = s != nullptr ? (uint32_t)s->sh_size : 0;

        s = find_section(e, CB0_PREFIX, f->name);
        if (s == nullptr || s->sh_size > MC_ARENA_CB0_SLOT) {
            MC_WARN_LOG("mc_module_load_data: %s has no usable constant bank 0", f->name);
            return MC_EINVAL;
        }

        f->cb0_bytes = (uint32_t)s->sh_size;
        f->cb0_image = calloc(1, MC_ARENA_CB0_SLOT);
        if (f->cb0_image == nullptr) {
            return MC_EALLOC;
        }

        if (s->sh_type != SHT_NOBITS) {
            memcpy(f->cb0_image, section_data(e, s), s->sh_size);
        }

        s = find_section(e, INFO_PREFIX, f->name);
        if (s == nullptr || !for_each_attr(section_data(e, s), s->sh_size, function_attr, f) ||
            !params_valid(f)) {
            MC_WARN_LOG("mc_module_load_data: %s has no readable parameter layout", f->name);
            return MC_EINVAL;
        }
    }

    for (i = 0; i < e->nsh; i++) {
        if (strcmp(section_name(e, &e->sh[i]), ".nv.info") == 0 &&
            !for_each_attr(section_data(e, &e->sh[i]), e->sh[i].sh_size, module_attr, c)) {
            return MC_EINVAL;
        }
    }

    return MC_OK;
}

mc_status_t mc__cubin_parse(const void *image, size_t len, unsigned dev_sm, struct mc_cubin *out) {
    struct mc_elf e = {};
    unsigned sm;
    mc_status_t rc;

    rc = elf_open(&e, image, len);
    if (rc != MC_OK) {
        return rc;
    }

    /* SASS runs on its own major version, at an equal or higher minor. */
    sm = (((const Elf64_Ehdr *)image)->e_flags >> 8) & 0xFFu;
    if (sm / 10 != dev_sm / 10 || sm % 10 > dev_sm % 10) {
        MC_WARN_LOG("mc_module_load_data: cubin is for sm_%u, this GPU is sm_%u", sm, dev_sm);
        return MC_EARCH;
    }

    return parse_functions(&e, out);
}

void mc__cubin_free(struct mc_cubin *c) {
    uint32_t i;

    if (c->functions != nullptr) {
        for (i = 0; i < c->nfunctions; i++) {
            free(c->functions[i].cb0_image);
        }
    }

    free(c->functions);
    free(c->strtab);
    memset(c, 0, sizeof(*c));
}
