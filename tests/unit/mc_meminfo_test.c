/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Host-only tests for what mc_mem_get_info reads: the dmem cgroup walk, on a
 * synthetic cgroup tree, and the three driver calls (CARD_INFO,
 * FB_GET_INFO_V2, MEMACCT_GET_IMPL), through a wrapped ioctl.
 */

#include "context/context.h"
#include "driver/rm.h"
#include "memory/meminfo.h"
#include "wrap.h"

#include <ctrl/ctrl0000/ctrl0000unix.h>
#include <ctrl/ctrl2080/ctrl2080fb.h>
#include <nv-ioctl-numbers.h>
#include <nv-ioctl.h>
#include <nv_escape.h>
#include <nvlimits.h>
#include <nvos.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define GIB (1ULL << 30)
#define REGION "nvidia/00000000:60:00.0/vidmem"
#define OTHER "nvidia/00000000:5E:00.0/vidmem"

static char root[64];

/* Write `text` to root/`dir`/`file`, creating `dir`. */
static void put(const char *dir, const char *file, const char *text) {
    char path[256];
    FILE *f;

    snprintf(path, sizeof(path), "%s%s", root, dir);
    mkdir(path, 0700);
    snprintf(path, sizeof(path), "%s%s/%s", root, dir, file);
    f = fopen(path, "w");
    fputs(text, f);
    fclose(f);
}

/* A cgroup at `dir` with `max` and `current` for REGION, and OTHER unlimited. */
static void level(const char *dir, const char *max, NvU64 current) {
    char text[160];

    snprintf(text, sizeof(text), "%s max\n%s %s\n", OTHER, REGION, max);
    put(dir, "dmem.max", text);
    snprintf(text, sizeof(text), "%s 0\n%s %llu\n", OTHER, REGION, (unsigned long long)current);
    put(dir, "dmem.current", text);
}

static void test_dmem_walk(void) {
    NvU64 max = 1;
    NvU64 avail = 1;
    char gib4[32];
    char gib8[32];

    snprintf(gib4, sizeof(gib4), "%llu", 4 * GIB);
    snprintf(gib8, sizeof(gib8), "%llu", 8 * GIB);
    snprintf(root, sizeof(root), "/tmp/mc_meminfo_test.XXXXXX");
    EXPECT(mkdtemp(root) != nullptr);

    /* No dmem files at all: not limited, outputs untouched. */
    EXPECT(!mc__dmem_limit(root, "/a/b/c", REGION, &max, &avail));
    EXPECT(max == 1 && avail == 1);

    /* Every level unlimited for this region. */
    level("/a", "max", 0);
    level("/a/b", "max", 0);
    level("/a/b/c", "max", GIB);
    EXPECT(!mc__dmem_limit(root, "/a/b/c", REGION, &max, &avail));

    /* The process's own cgroup limits: what libcuda reports too. */
    level("/a/b/c", gib4, GIB);
    EXPECT(mc__dmem_limit(root, "/a/b/c", REGION, &max, &avail));
    EXPECT(max == 4 * GIB && avail == 3 * GIB);

    /* Only an ancestor limits: libcuda stops at /a/b/c and reports no limit. */
    level("/a/b/c", "max", GIB);
    level("/a", gib4, 3 * GIB + GIB / 2);
    EXPECT(mc__dmem_limit(root, "/a/b/c", REGION, &max, &avail));
    EXPECT(max == 4 * GIB && avail == GIB / 2);

    /* Two levels: the smallest max and the smallest headroom, from different
     * levels. */
    level("/a/b", gib8, GIB);
    level("/a", gib4, 3 * GIB);
    EXPECT(mc__dmem_limit(root, "/a/b/c", REGION, &max, &avail));
    EXPECT(max == 4 * GIB && avail == GIB);

    /* Usage above a lowered limit leaves nothing. */
    level("/a", gib4, 5 * GIB);
    EXPECT(mc__dmem_limit(root, "/a/b/c", REGION, &max, &avail));
    EXPECT(max == 4 * GIB && avail == 0);

    /* Another card's limit does not apply. */
    EXPECT(!mc__dmem_limit(root, "/a/b/c", OTHER, &max, &avail));

    char cmd[96];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
    EXPECT(system(cmd) == 0);
}

/* What the wrapped ioctl saw, and what it answers. */
static struct {
    int calls;
    unsigned long request;
    NVOS54_PARAMETERS control;
    NvU32 fb_index[8];
    NvU32 fb_count;
} seen;

/* The test's context has no channel pool, so it never faults; context.c,
 * which holds the real check, is not linked. */
mc_status_t mc__ctx_fault(const mc_ctx_t *ctx) {
    (void)ctx;
    return MC_OK;
}

int __wrap_ioctl(int fd, unsigned long request, ...) {
    va_list args;
    void *arg;

    (void)fd;
    va_start(args, request);
    arg = va_arg(args, void *);
    va_end(args);

    seen.calls++;
    seen.request = request;

    if (_IOC_NR(request) == NV_ESC_CARD_INFO) {
        nv_ioctl_card_info_t *ci = arg;

        ci[0] = (nv_ioctl_card_info_t){.valid = NV_TRUE, .minor_number = 0};
        ci[1] = (nv_ioctl_card_info_t){
            .valid = NV_TRUE,
            .minor_number = 1,
            .pci_info = {.domain = 0, .bus = 0x60, .slot = 0},
        };
        return 0;
    }

    if (_IOC_NR(request) == NV_ESC_RM_CONTROL) {
        NVOS54_PARAMETERS *p = arg;

        seen.control = *p;
        if (p->cmd == NV2080_CTRL_CMD_FB_GET_INFO_V2) {
            NV2080_CTRL_FB_GET_INFO_V2_PARAMS *fb = (void *)(uintptr_t)p->params;

            seen.fb_count = fb->fbInfoListSize;
            for (NvU32 i = 0; i < fb->fbInfoListSize && i < 8; i++) {
                seen.fb_index[i] = fb->fbInfoList[i].index;
                fb->fbInfoList[i].data =
                    fb->fbInfoList[i].index == NV2080_CTRL_FB_INFO_INDEX_HEAP_FREE   ? 7172736
                    : fb->fbInfoList[i].index == NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE ? 15376576
                                                                                     : 0;
            }
        }
#if MC_NV_HAVE_MEMACCT_GET_IMPL
        if (p->cmd == NV0000_CTRL_OS_UNIX_CMD_MEMACCT_GET_IMPL) {
            ((NV0000_CTRL_OS_UNIX_MEMACCT_GET_IMPL_PARAMS *)(uintptr_t)p->params)->impl =
                NV0000_CTRL_CMD_OS_UNIX_MEMACCT_IMPL_OS;
        }
#endif
        p->status = NV_OK;
        return 0;
    }

    return -1;
}

static void test_card_info(void) {
    nv_ioctl_card_info_t ci[NV_MAX_DEVICES] = {};

    seen = (typeof(seen)){};
    EXPECT(mc__rm_card_table(3, ci) == NV_OK);
    /* Room for every card, as libcuda passes: 2304 bytes. */
    EXPECT(_IOC_SIZE(seen.request) == NV_MAX_DEVICES * sizeof(nv_ioctl_card_info_t));
    EXPECT(_IOC_SIZE(seen.request) == 2304);
    EXPECT(ci[1].valid && ci[1].minor_number == 1 && ci[1].pci_info.bus == 0x60);
    EXPECT(!ci[2].valid);
}

static void test_fb_heap(void) {
    NvU64 free_bytes = 0;
    NvU64 size = 0;

    seen = (typeof(seen)){};
    EXPECT(mc__rm_fb_heap(3, 0xc1, 0xc5, &free_bytes, &size) == NV_OK);
    EXPECT(seen.calls == 1);
    EXPECT(seen.control.hClient == 0xc1 && seen.control.hObject == 0xc5);
    EXPECT(seen.control.paramsSize == sizeof(NV2080_CTRL_FB_GET_INFO_V2_PARAMS));
    /* libcuda's list, in its order (captured on 615.71.09). */
    NvU32 i = 0;
    EXPECT(seen.fb_index[i++] == NV2080_CTRL_FB_INFO_INDEX_HEAP_FREE);
#if MC_NV_HAVE_FB_INFO_HEAP_RECLAIMABLE
    EXPECT(seen.fb_index[i++] == NV2080_CTRL_FB_INFO_INDEX_HEAP_RECLAIMABLE);
#endif
    EXPECT(seen.fb_index[i++] == NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE);
    EXPECT(seen.fb_index[i++] == NV2080_CTRL_FB_INFO_INDEX_FB_TAX_SIZE_KB);
    EXPECT(seen.fb_count == i);
    /* KiB from RM, bytes out: the A2's figures. */
    EXPECT(free_bytes == 7344881664ULL && size == 15745613824ULL);
}

static void test_memacct_impl(void) {
    NvU32 impl = 99;
    NV_STATUS st;

    seen = (typeof(seen)){};
    st = mc__rm_memacct_impl(3, 0xc1, &impl);
#if MC_NV_HAVE_MEMACCT_GET_IMPL
    EXPECT(st == NV_OK && impl == NV0000_CTRL_CMD_OS_UNIX_MEMACCT_IMPL_OS);
    EXPECT(seen.calls == 1);
    EXPECT(seen.control.hClient == 0xc1 && seen.control.hObject == 0xc1);
    EXPECT(seen.control.cmd == 0x3d0f && seen.control.paramsSize == 4);
#else
    EXPECT(st == NV_ERR_NOT_SUPPORTED && impl == 99);
    EXPECT(seen.calls == 0);
#endif
}

int main(void) {
    test_dmem_walk();
    test_card_info();
    test_fb_heap();
    test_memacct_impl();

    if (failures != 0) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }

    puts("mc_meminfo_test: ok");
    return 0;
}
