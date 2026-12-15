/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/meminfo.c — mc_mem_get_info: the free and total device memory this
 * process may use.
 *
 * libcuda's cuMemGetInfo, measured on an A2 (615.71.09):
 *   - the first call asks MEMACCT_GET_IMPL on the root client;
 *   - every call reads the process's dmem cgroup files, then asks
 *     FB_GET_INFO_V2 for the heap's free and total size;
 *   - free = min(HEAP_FREE, dmem.max - dmem.current) and
 *     total = min(HEAP_SIZE, dmem.max), for the card's own region.
 * libcuda stops at the nearest cgroup that has a dmem.max.  The kernel charges
 * every ancestor, so a stricter ancestor bounds what an allocation may take;
 * libmc takes the tightest limit over the whole path, and agrees with libcuda
 * whenever only one level limits the card.
 */
#include "memory/meminfo.h"

#include "context/context.h"
#include "driver/rm.h"

#include <mc/mc.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The value of `region` in the dmem file `dir`/`file`, whose lines are
 * "<region> <bytes|max>".  False when the file or the line is missing. */
static bool read_region(const char *dir, const char *file, const char *region, char *val,
                        size_t val_size) {
    char path[PATH_MAX];
    char line[256];
    size_t len = strlen(region);
    bool found = false;
    FILE *f;

    if (snprintf(path, sizeof(path), "%s/%s", dir, file) >= (int)sizeof(path)) {
        return false;
    }

    f = fopen(path, "re");
    if (f == nullptr) {
        return false;
    }

    while (!found && fgets(line, sizeof(line), f) != nullptr) {
        if (strncmp(line, region, len) == 0 && line[len] == ' ') {
            snprintf(val, val_size, "%s", line + len + 1);
            val[strcspn(val, "\n")] = '\0';
            found = true;
        }
    }

    fclose(f);
    return found;
}

bool mc__dmem_limit(const char *root, const char *cg, const char *region, NvU64 *out_max,
                    NvU64 *out_avail) {
    char dir[PATH_MAX];
    size_t root_len = strlen(root);
    bool limited = false;
    NvU64 max_min = UINT64_MAX;
    NvU64 avail_min = UINT64_MAX;

    if (snprintf(dir, sizeof(dir), "%s%s", root, cg) >= (int)sizeof(dir)) {
        return false;
    }

    for (;;) {
        char val[32];

        if (read_region(dir, "dmem.max", region, val, sizeof(val)) && strcmp(val, "max") != 0) {
            NvU64 max = strtoull(val, nullptr, 10);
            NvU64 cur = 0;
            NvU64 avail;

            if (read_region(dir, "dmem.current", region, val, sizeof(val))) {
                cur = strtoull(val, nullptr, 10);
            }

            avail = max > cur ? max - cur : 0;
            max_min = max < max_min ? max : max_min;
            avail_min = avail < avail_min ? avail : avail_min;
            limited = true;
        }

        char *slash = strrchr(dir, '/');
        if (slash == nullptr || (size_t)(slash - dir) < root_len) {
            break;
        }

        *slash = '\0';
    }

    if (limited) {
        *out_max = max_min;
        *out_avail = avail_min;
    }

    return limited;
}

/* This process's cgroup2 path, from the "0::" line of /proc/self/cgroup. */
static bool self_cgroup(char *out, size_t out_size) {
    char line[PATH_MAX];
    bool found = false;
    FILE *f = fopen("/proc/self/cgroup", "re");

    if (f == nullptr) {
        return false;
    }

    while (!found && fgets(line, sizeof(line), f) != nullptr) {
        if (strncmp(line, "0::", 3) == 0) {
            snprintf(out, out_size, "%s", line + 3);
            out[strcspn(out, "\n")] = '\0';
            found = true;
        }
    }

    fclose(f);
    return found;
}

mc_status_t mc_mem_get_info(mc_ctx_t *ctx, size_t *out_free, size_t *out_total) {
    MC_CTX_REQUIRED(ctx);
    char region[64];
    char cg[PATH_MAX];
    NvU64 heap_free = 0;
    NvU64 heap_size = 0;
    NvU64 max;
    NvU64 avail;
    bool limited = false;

    if (out_total == nullptr) {
        return MC_EINVAL;
    }

    /* libcuda returns CUDA_SUCCESS for a NULL free and asks RM nothing (memory/mem_states,
     * null_out).  Whether it writes total then, and what a NULL total returns, was not measured:
     * total is left alone. */
    if (out_free == nullptr) {
        return MC_OK;
    }

    /* Asked because libcuda asks it; the answer is not needed.  RM registers
     * the card's dmem region only under the OS implementation (memacct.c), so
     * the walk below finds a limit exactly when one applies.  Under FALLBACK
     * the limits live in RM instead, and what libcuda does then is unmeasured. */
    if (!ctx->memacct_asked) {
        NvU32 impl;

        (void)mc__rm_memacct_impl(ctx->ctl_fd, ctx->h_client, &impl);
        ctx->memacct_asked = true;
    }

    /* The region name RM registers the card under (osCgroupRegisterRegion). */
    snprintf(region, sizeof(region), "nvidia/%08X:%02X:%02X.0/vidmem", ctx->pci_domain,
             ctx->pci_bus, ctx->pci_slot);
    if (self_cgroup(cg, sizeof(cg))) {
        limited = mc__dmem_limit("/sys/fs/cgroup", cg, region, &max, &avail);
    }

    if (mc__rm_fb_heap(ctx->ctl_fd, ctx->h_client, ctx->h_subdevice, &heap_free, &heap_size) !=
        NV_OK) {
        return MC_EIOCTL;
    }

    if (limited) {
        heap_size = heap_size < max ? heap_size : max;
        heap_free = heap_free < avail ? heap_free : avail;
    }

    *out_free = (size_t)heap_free;
    *out_total = (size_t)heap_size;
    return MC_OK;
}
