/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * module/cubin.h — the cubin reader: an nvcc -cubin image parsed into the
 * kernels it carries.  Implemented by module/cubin.c; module/module.c loads the
 * result onto the device and launches from it.
 *
 * Parsing touches no device and allocates only the function table, the name
 * table and each kernel's constant bank 0 image.  Each kernel's `code` points
 * into the caller's image, so the image must outlive the parse.
 */
#ifndef MC_MODULE_CUBIN_H
#define MC_MODULE_CUBIN_H

#include <mc/mc.h>

#include <stddef.h>
#include <stdint.h>

#define MC_CUBIN_MAX_PARAMS 512

/* One kernel parameter's place in its parameter block. */
struct mc_param {
    uint16_t offset; /* from the parameter base */
    uint16_t size;
};

/* One kernel of a module, as its cubin describes it. */
struct mc_function {
    mc_module_t *module;  /* the owning module; module/module.c sets it */
    const char *name;     /* into the cubin's strtab */
    const uint8_t *code;  /* the kernel's SASS, inside the image */
    uint64_t code_bytes;  /* size of `code` */
    uint64_t code_offset; /* where the SASS sits in the module's code allocation */
    uint32_t registers;
    uint32_t barriers;
    uint32_t static_shared;
    uint32_t param_base;
    uint32_t param_bytes;
    uint32_t local_bytes; /* frame or stack; launches refused when non-zero */
    uint32_t symbol;
    uint32_t cb0_bytes;
    uint8_t *cb0_image; /* constant bank 0 as the cubin ships it, MC_ARENA_CB0_SLOT bytes */
    uint32_t nparams;
    struct mc_param params[MC_CUBIN_MAX_PARAMS];
};

/* A parsed cubin: its kernels, and the size of the one code allocation that
 * holds all of them. */
struct mc_cubin {
    uint32_t nfunctions;
    struct mc_function *functions;
    char *strtab;        /* copy of the section-name table; names point into it */
    uint64_t code_bytes; /* the kernels' code, laid out at each code_offset */
};

/* Parse `image` as a cubin for an SM of version `dev_sm` (86 for sm_86) into
 * `out`.  Refuses a cubin whose SASS does not run on that SM, with MC_EARCH,
 * and one with sections it cannot load, with MC_EUNSUPPORTED.  On failure
 * `out` holds whatever was allocated, for mc__cubin_free. */
mc_status_t mc__cubin_parse(const void *image, size_t len, unsigned dev_sm, struct mc_cubin *out);

/* Release everything mc__cubin_parse allocated.  Safe on a partly parsed or
 * zeroed `c`. */
void mc__cubin_free(struct mc_cubin *c);

#endif /* MC_MODULE_CUBIN_H */
