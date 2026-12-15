/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_device_block_params_test — the request mc__rm_alloc_device_block makes, as
 * libcuda's cuMemAlloc and pool chunks ask it on an A2 (the entry records of
 * probes/memory/mem_alloc_large in libcuda-research): attr 0x18000000
 * (ALLOW_NONCONTIGUOUS), 0x38000000 with COHERENCY_CACHED, attr2 0.  RM, not the
 * request, picks contiguous or noncontiguous huge pages.  NV_ESC_RM_ALLOC is
 * wrapped, so no GPU is needed.
 */

#include "driver/rm_memory.h"
#include "wrap.h"

#include <class/cl0040.h>
#include <nv_escape.h>
#include <nvos.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

static int failures;
static NVOS64_PARAMETERS seen_alloc;
static NV_MEMORY_ALLOCATION_PARAMS seen_params;
static NV_STATUS fake_rm_status = NV_OK;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int __wrap_ioctl(int fd, unsigned long request, ...) {
    NVOS64_PARAMETERS *p;
    va_list args;

    (void)fd;
    EXPECT(_IOC_NR(request) == (NV_ESC_RM_ALLOC & 0xff));
    va_start(args, request);
    p = va_arg(args, NVOS64_PARAMETERS *);
    va_end(args);
    seen_alloc = *p;
    memcpy(&seen_params, (const void *)(uintptr_t)p->pAllocParms, sizeof(seen_params));
    p->status = fake_rm_status;
    return 0;
}

int main(void) {
    NvHandle h = 0;

    EXPECT(mc__rm_alloc_device_block(7, 0x1000, 0x2000, 0x40200000ULL, false, &h) == NV_OK);
    EXPECT(seen_alloc.hClass == NV01_MEMORY_LOCAL_USER && seen_alloc.hObjectParent == 0x2000);
    EXPECT(seen_params.attr == 0x18000000u);
    EXPECT(seen_params.attr2 == 0u);
    EXPECT(seen_params.flags == 0x1c101u);
    EXPECT(seen_params.size == 0x40200000ULL && seen_params.alignment == 0x200000ULL);

    EXPECT(mc__rm_alloc_device_block(7, 0x1000, 0x2000, 32ULL << 20, true, &h) == NV_OK);
    EXPECT(seen_params.attr == 0x38000000u && seen_params.attr2 == 0u);

    fake_rm_status = NV_ERR_NO_MEMORY;
    EXPECT(mc__rm_alloc_device_block(7, 0x1000, 0x2000, 32ULL << 30, false, &h) ==
           NV_ERR_NO_MEMORY);
    if (failures == 0) {
        printf("PASS: device block requests\n");
    }

    return failures != 0;
}
