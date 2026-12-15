/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_block.mc.c — libmc's twin of mem_block.c: the same sections, made with
 * mc_malloc_device and mc_free, so `parity diff memory/mem_block` compares
 * the sub-allocator and the window behaviour.
 *
 * Every window-fill allocation is a section, as in mem_block.c, so the
 * sections line up even where libmc's windows differ.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>

#define KIB(n) ((size_t)(n) << 10)
#define MIB(n) ((size_t)(n) << 20)

#define WINDOWS_LEFT 2

static const struct {
    const char *name;
    size_t bytes;
} classes[] = {
    {"64KiB", KIB(64)},
    {"256KiB", KIB(256)},
    {"1MiB", MIB(1)},
    {"1MiB+4KiB", MIB(1) + KIB(4)},
};

static const struct {
    const char *name;
    size_t bytes;
} odd[] = {
    {"1B", 1},          {"1B", 1}, {"4KiB+1", KIB(4) + 1},   {"1B", 1},
    {"64KiB", KIB(64)}, {"1B", 1}, {"64KiB+1", KIB(64) + 1}, {"1B", 1},
};

#define NODD (sizeof(odd) / sizeof(odd[0]))

#define PIECES 8
static const int free_order[PIECES] = {3, 7, 0, 1, 2, 4, 5, 6};

/* A failed mc_malloc_* returns a status and a NULL pointer; the status names the failure. */
static void report_ptr(const char *label, mc_status_t rc, const void *p) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    PARITY_CHECK(p != nullptr);
}

static void report_free(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static const char *reused(const void *p, const void *a, const void *b) {
    return p == a || p == b ? "reused" : "distinct";
}

static const char *in_hole(const void *p, const void *base, size_t len) {
    uintptr_t x = (uintptr_t)p;
    uintptr_t lo = (uintptr_t)base;

    return x >= lo && x < lo + len ? "reused" : "distinct";
}

static const char *busy(mc_status_t rc) {
    return rc == MC_OK ? "idle" : "busy";
}

static long long diff(const void *a, const void *b) {
    return (long long)((uintptr_t)a - (uintptr_t)b);
}

int main(void) {
    mc_ctx_t *ctx;
    void *piece[PIECES] = {nullptr};
    void *hole_reuse[2] = {nullptr};
    void *odd_ptr[NODD];
    void *split[4] = {nullptr};
    void *large[2] = {nullptr};
    void *cls_first[sizeof(classes) / sizeof(classes[0])] = {nullptr};
    void *cls_second[sizeof(classes) / sizeof(classes[0])] = {nullptr};
    static void *window[1024];
    size_t nwindow = 0;
    size_t window_start[WINDOWS_LEFT + 2] = {};
    mc_status_t rc;
    char label[96];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
        snprintf(label, sizeof(label), "cuMemAlloc/%s/first", classes[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_device(ctx, classes[i].bytes, &cls_first[i]);
        }

        report_ptr(label, rc, cls_first[i]);
        snprintf(label, sizeof(label), "cuMemAlloc/%s/second", classes[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_device(ctx, classes[i].bytes, &cls_second[i]);
        }

        PARITY_RESULT(label, "%s offset %lld", parity_mc_status(rc),
                      diff(cls_second[i], cls_first[i]));
        PARITY_CHECK(cls_second[i] != nullptr);
        printf("%s -> %p, %p\n", classes[i].name, cls_first[i], cls_second[i]);
    }

    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
        snprintf(label, sizeof(label), "cuMemFree/%s/first", classes[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, cls_first[i]);
        }

        report_free(label, rc);
        snprintf(label, sizeof(label), "cuMemFree/%s/second", classes[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, cls_second[i]);
        }

        report_free(label, rc);
    }

    PARITY_SECTION("cuMemAlloc/4KiB/piece/0") {
        rc = mc_malloc_device(ctx, KIB(4), &piece[0]);
    }

    report_ptr("cuMemAlloc/4KiB/piece/0", rc, piece[0]);
    for (int i = 1; i < PIECES; i++) {
        rc = mc_malloc_device(ctx, KIB(4), &piece[i]);
    }

    for (int i = 0; i < PIECES; i++) {
        printf("piece %d -> %p\n", i, piece[i]);
    }

    for (int k = 0; k < PIECES; k++) {
        int i = free_order[k];
        snprintf(label, sizeof(label), "cuMemFree/4KiB/order/%d", k + 1);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, piece[i]);
        }

        report_free(label, rc);
        if (k < PIECES - 1) {
            piece[i] = nullptr;
        }
    }

    PARITY_CHECK(mc_malloc_device(ctx, KIB(4), &piece[0]) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, KIB(4), &piece[1]) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, KIB(4), &piece[2]) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, KIB(4), &piece[3]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, piece[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, piece[2]) == MC_OK);
    PARITY_SECTION("cuMemAlloc/4KiB/hole/first") {
        rc = mc_malloc_device(ctx, KIB(4), &hole_reuse[0]);
    }

    report_ptr("cuMemAlloc/4KiB/hole/first", rc, hole_reuse[0]);
    PARITY_RESULT("cuMemAlloc/4KiB/hole/first/placement", "%s",
                  reused(hole_reuse[0], piece[1], piece[2]));
    PARITY_SECTION("cuMemAlloc/4KiB/hole/second") {
        rc = mc_malloc_device(ctx, KIB(4), &hole_reuse[1]);
    }

    report_ptr("cuMemAlloc/4KiB/hole/second", rc, hole_reuse[1]);
    PARITY_RESULT("cuMemAlloc/4KiB/hole/second/placement", "%s",
                  reused(hole_reuse[1], piece[1], piece[2]));
    printf("hole reuse -> %p, %p (freed %p, %p)\n", hole_reuse[0], hole_reuse[1], piece[1],
           piece[2]);
    PARITY_CHECK(mc_free(ctx, hole_reuse[0]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, hole_reuse[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, piece[0]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, piece[3]) == MC_OK);

    for (size_t i = 0; i < NODD; i++) {
        snprintf(label, sizeof(label), "cuMemAlloc/odd/%zu-%s", i, odd[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_device(ctx, odd[i].bytes, &odd_ptr[i]);
        }

        report_ptr(label, rc, odd_ptr[i]);
        printf("odd %zu %s -> %p (+0x%llx)\n", i, odd[i].name, odd_ptr[i],
               i ? (unsigned long long)((char *)odd_ptr[i] - (char *)odd_ptr[i - 1]) : 0ull);
        PARITY_RESULT("cuMemAlloc/odd/step", "%zu %s step %lld", i, odd[i].name,
                      i ? diff(odd_ptr[i], odd_ptr[i - 1]) : 0ll);
    }

    for (size_t i = 0; i < NODD; i++) {
        void *base = nullptr;
        size_t range = 0;
        rc = mc_mem_get_address_range(ctx, odd_ptr[i], &base, &range);
        PARITY_RESULT("cuMemAlloc/odd/range", "%zu %s %s base %s size %zu", i, odd[i].name,
                      parity_mc_status(rc), base == odd_ptr[i] ? "the pointer" : "other", range);
        PARITY_CHECK(rc == MC_OK);
        printf("odd %zu %s range -> base %p size 0x%zx\n", i, odd[i].name, base, range);
    }

    for (size_t i = 0; i < NODD; i++) {
        PARITY_CHECK(mc_free(ctx, odd_ptr[i]) == MC_OK);
    }

    PARITY_CHECK(mc_malloc_device(ctx, KIB(64), &split[0]) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, KIB(4), &split[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, split[0]) == MC_OK);
    PARITY_SECTION("cuMemAlloc/4KiB/split/first") {
        rc = mc_malloc_device(ctx, KIB(4), &split[2]);
    }

    report_ptr("cuMemAlloc/4KiB/split/first", rc, split[2]);
    PARITY_RESULT("cuMemAlloc/4KiB/split/first/placement", "%s",
                  in_hole(split[2], split[0], KIB(64)));
    PARITY_SECTION("cuMemAlloc/4KiB/split/second") {
        rc = mc_malloc_device(ctx, KIB(4), &split[3]);
    }

    report_ptr("cuMemAlloc/4KiB/split/second", rc, split[3]);
    PARITY_RESULT("cuMemAlloc/4KiB/split/second/placement", "%s",
                  in_hole(split[3], split[0], KIB(64)));
    printf("split -> %p, %p (hole %p, 64 KiB; next %p)\n", split[2], split[3], split[0], split[1]);
    for (int i = 1; i < 4; i++) {
        PARITY_CHECK(mc_free(ctx, split[i]) == MC_OK);
    }

    PARITY_SECTION("cuMemAlloc/2MiB+4KiB") {
        rc = mc_malloc_device(ctx, MIB(2) + KIB(4), &large[0]);
    }

    report_ptr("cuMemAlloc/2MiB+4KiB", rc, large[0]);
    PARITY_SECTION("cuMemAlloc/4KiB/after-2MiB+4KiB") {
        rc = mc_malloc_device(ctx, KIB(4), &large[1]);
    }

    report_ptr("cuMemAlloc/4KiB/after-2MiB+4KiB", rc, large[1]);
    printf("large -> %p, then 4 KiB -> %p\n", large[0], large[1]);
    {
        void *base = nullptr;
        size_t range = 0;
        rc = mc_mem_get_address_range(ctx, (char *)large[0] + MIB(2), &base, &range);
        PARITY_RESULT("cuMemAlloc/2MiB+4KiB/range", "%s base %s size %zu", parity_mc_status(rc),
                      base == large[0] ? "the pointer" : "other", range);
        PARITY_CHECK(rc == MC_OK);
        printf("large range -> base %p size 0x%zx\n", base, range);
    }

    PARITY_CHECK(mc_free(ctx, large[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, large[0]) == MC_OK);
    PARITY_SECTION("cuMemAlloc/1MiB+4KiB/alone") {
        rc = mc_malloc_device(ctx, MIB(1) + KIB(4), &large[0]);
    }

    report_ptr("cuMemAlloc/1MiB+4KiB/alone", rc, large[0]);
    PARITY_SECTION("cuMemAlloc/4KiB/after-1MiB+4KiB") {
        rc = mc_malloc_device(ctx, KIB(4), &large[1]);
    }

    report_ptr("cuMemAlloc/4KiB/after-1MiB+4KiB", rc, large[1]);
    printf("1MiB+4KiB -> %p, then 4 KiB -> %p\n", large[0], large[1]);
    PARITY_CHECK(mc_free(ctx, large[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, large[0]) == MC_OK);

    /* Windows: as in mem_block.c. */
    int left = 0;
    for (nwindow = 0; nwindow < sizeof(window) / sizeof(window[0]); nwindow++) {
        uint64_t prev = nwindow ? (uint64_t)(uintptr_t)window[nwindow - 1] : 0;
        snprintf(label, sizeof(label), "cuMemAlloc/2MiB/fill/%zu", nwindow);
        PARITY_SECTION(label) {
            rc = mc_malloc_device(ctx, MIB(2), &window[nwindow]);
        }

        report_ptr(label, rc, window[nwindow]);
        uint64_t va = (uint64_t)(uintptr_t)window[nwindow];
        int opened = nwindow > 0 && va != prev + MIB(2);
        PARITY_RESULT("cuMemAlloc/2MiB/fill/window", "%zu window %d %s", nwindow, left + 1 + opened,
                      opened ? "new" : "same");
        printf("window %d block %4zu -> 0x%llx%s\n", left + 1 + opened, nwindow,
               (unsigned long long)va, opened ? "  (new window)" : "");
        if (opened) {
            window_start[++left] = nwindow;
            if (left == WINDOWS_LEFT) {
                nwindow++;
                break;
            }
        }
    }

    PARITY_CHECK(left == WINDOWS_LEFT);
    window_start[left + 1] = nwindow;

    for (int w = 0; w <= WINDOWS_LEFT; w++) {
        for (size_t i = window_start[w]; i < window_start[w + 1]; i++) {
            const char *which = i + 1 == window_start[w + 1] ? "last"
                                : i == window_start[w]       ? "first"
                                                             : nullptr;
            if (which) {
                snprintf(label, sizeof(label), "cuMemFree/2MiB/window/%d/%s", w + 1, which);
                PARITY_SECTION(label) {
                    rc = mc_free(ctx, window[i]);
                }

                report_free(label, rc);
            } else {
                PARITY_CHECK(mc_free(ctx, window[i]) == MC_OK);
            }
        }
    }

    {
        mc_stream_t *stream;
        void *src;
        void *dst;
        mc_status_t before;
        mc_status_t after;
        PARITY_CHECK(mc_stream_create(ctx, &stream) == MC_OK);
        PARITY_CHECK(mc_malloc_device(ctx, MIB(1024), &src) == MC_OK);
        rc = mc_malloc_device(ctx, MIB(1024), &dst);
        PARITY_CHECK(src != nullptr && dst != nullptr);
        PARITY_CHECK(mc_memcpy_async(ctx, dst, src, MIB(1024), stream) == MC_OK);
        before = mc_stream_query(ctx, stream);
        PARITY_SECTION("cuMemFree/in-flight") {
            rc = mc_free(ctx, dst);
        }

        report_free("cuMemFree/in-flight", rc);
        after = mc_stream_query(ctx, stream);
        PARITY_RESULT("cuMemFree/in-flight/stream", "%s before, %s after", parity_mc_status(before),
                      parity_mc_status(after));
        printf("in flight -> stream %s before the free, %s after\n", busy(before), busy(after));
        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);

        static const struct {
            const char *label;
            size_t bytes;
        } unrelated[] = {
            {"cuMemFree/unrelated-busy/object", MIB(64)},
            {"cuMemFree/unrelated-busy/piece", KIB(4)},
        };

        PARITY_CHECK(mc_malloc_device(ctx, MIB(1024), &dst) == MC_OK);
        void *keep = nullptr;
        PARITY_CHECK(mc_malloc_device(ctx, KIB(4), &keep) == MC_OK);
        PARITY_CHECK(dst != nullptr && keep != nullptr);
        for (size_t i = 0; i < 2; i++) {
            void *other = nullptr;
            rc = mc_malloc_device(ctx, unrelated[i].bytes, &other);
            PARITY_CHECK(other != nullptr);
            PARITY_CHECK(mc_memcpy_async(ctx, dst, src, MIB(1024), stream) == MC_OK);
            before = mc_stream_query(ctx, stream);
            PARITY_SECTION(unrelated[i].label) {
                rc = mc_free(ctx, other);
            }

            report_free(unrelated[i].label, rc);
            after = mc_stream_query(ctx, stream);
            PARITY_RESULT("cuMemFree/unrelated-busy/stream", "%s %s before, %s after",
                          unrelated[i].label, parity_mc_status(before), parity_mc_status(after));
            printf("%s -> stream %s before the free, %s after\n", unrelated[i].label, busy(before),
                   busy(after));
            PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
        }

        PARITY_CHECK(mc_free(ctx, keep) == MC_OK);
        PARITY_CHECK(mc_free(ctx, dst) == MC_OK);
        PARITY_CHECK(mc_free(ctx, src) == MC_OK);
        PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    }

    {
        static const struct {
            const char *label;
            int ordinal;
        } others[] = {
            {"cuMemFree/other-ctx-busy/same-gpu", 0},
            {"cuMemFree/other-ctx-busy/other-gpu", 1},
        };

        for (size_t i = 0; i < 2; i++) {
            mc_init_params_t params = {.size = sizeof(mc_init_params_t),
                                       .features = PARITY_MC_FEATURES,
                                       .device = others[i].ordinal};
            mc_ctx_t *other;
            mc_stream_t *stream;
            void *victim = nullptr;
            PARITY_CHECK(mc_malloc_device(ctx, MIB(64), &victim) == MC_OK);
            PARITY_CHECK(victim != nullptr);
            PARITY_CHECK(mc_init_ex(&other, &params) == MC_OK);
            PARITY_CHECK(mc_stream_create(other, &stream) == MC_OK);
            void *src = nullptr;
            PARITY_CHECK(mc_malloc_device(other, MIB(1024), &src) == MC_OK);
            void *dst = nullptr;
            rc = mc_malloc_device(other, MIB(1024), &dst);
            PARITY_CHECK(src != nullptr && dst != nullptr);
            PARITY_CHECK(mc_memcpy_async(other, dst, src, MIB(1024), stream) == MC_OK);
            mc_status_t before = mc_stream_query(other, stream);
            PARITY_SECTION(others[i].label) {
                rc = mc_free(ctx, victim);
            }

            report_free(others[i].label, rc);
            mc_status_t after = mc_stream_query(other, stream);
            PARITY_RESULT("cuMemFree/other-ctx-busy/stream", "%s %s before, %s after",
                          others[i].label, parity_mc_status(before), parity_mc_status(after));
            printf("%s -> other stream %s before the free, %s after\n", others[i].label,
                   busy(before), busy(after));
            PARITY_CHECK(mc_stream_synchronize(other, stream) == MC_OK);
            PARITY_CHECK(mc_free(other, dst) == MC_OK);
            PARITY_CHECK(mc_free(other, src) == MC_OK);
            PARITY_CHECK(mc_stream_destroy(other, stream) == MC_OK);
            PARITY_CHECK(mc_fini(other) == MC_OK);
        }
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
