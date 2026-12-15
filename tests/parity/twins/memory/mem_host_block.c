/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_host_block.mc.c — libmc's twin of mem_host_block.c: the same sections,
 * made with libmc's nearest calls, so `parity diff memory/mem_host_block`
 * compares the host-block packing.
 *
 *   cuMemAllocHost / cuMemFreeHost  ->  mc_malloc_host(ctx, n) / mc_free
 *   cuMemHostAlloc(WRITECOMBINED)   ->  mc_malloc_host_wc(ctx, n)
 *   cuMemAlloc / cuMemFree          ->  mc_malloc_device(ctx, n) / mc_free
 *   cuMemGetAddressRange            ->  mc_mem_get_address_range
 *   cuMemcpyDtoDAsync, cuStreamQuery ->  mc_memcpy_async, mc_stream_query
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define KIB(n) ((size_t)(n) << 10)
#define MIB(n) ((size_t)(n) << 20)

static const struct {
    const char *name;
    size_t bytes;
} classes[] = {
    {"64KiB", KIB(64)},
    {"256KiB", KIB(256)},
    {"1MiB", MIB(1)},
    {"1MiB+4KiB", MIB(1) + KIB(4)},
};

#define NCLASS (sizeof(classes) / sizeof(classes[0]))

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

static unsigned long long u(const void *p) {
    return (unsigned long long)(uintptr_t)p;
}

static long long diff(const void *a, const void *b) {
    return (long long)((uintptr_t)a - (uintptr_t)b);
}

static const char *in_hole(const void *p, const void *base, size_t len) {
    return (uintptr_t)p >= (uintptr_t)base && (uintptr_t)p < (uintptr_t)base + len ? "reused"
                                                                                   : "distinct";
}

static const char *reused(const void *p, const void *a, const void *b) {
    return p == a || p == b ? "reused" : "distinct";
}

static const char *busy(mc_status_t rc) {
    return rc == MC_OK ? "idle" : "busy";
}

/* Print the /proc/self/maps line that holds `p`, or that none does: the
 * result is whether `p` is mapped, and the line itself is free-form. */
static void show_mapping(const char *what, void *p) {
    char line[512];
    FILE *maps = fopen("/proc/self/maps", "r");
    bool found = false;

    while (maps != nullptr && fgets(line, sizeof(line), maps) != nullptr) {
        unsigned long long lo;
        unsigned long long hi;
        if (sscanf(line, "%llx-%llx", &lo, &hi) == 2 && lo <= u(p) && u(p) < hi) {
            printf("%s -> %s", what, line);
            found = true;
        }
    }

    if (maps != nullptr) {
        fclose(maps);
    }

    PARITY_RESULT(what, "%s", found ? "mapped" : "not mapped");
    if (!found) {
        printf("%s -> not mapped\n", what);
    }
}

int main(void) {
    mc_status_t rc;
    mc_ctx_t *ctx;
    void *cls_first[NCLASS] = {nullptr};
    void *cls_second[NCLASS] = {nullptr};
    void *piece[PIECES] = {nullptr};
    void *hole[2] = {nullptr};
    void *odd_ptr[NODD] = {nullptr};
    void *split[4] = {nullptr};
    void *large[2] = {nullptr};
    char label[96];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    for (size_t i = 0; i < NCLASS; i++) {
        snprintf(label, sizeof(label), "cuMemAllocHost/%s/first", classes[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_host(ctx, classes[i].bytes, &cls_first[i]);
        }

        report_ptr(label, rc, cls_first[i]);
        snprintf(label, sizeof(label), "cuMemAllocHost/%s/second", classes[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_host(ctx, classes[i].bytes, &cls_second[i]);
        }

        PARITY_RESULT(label, "%s offset %lld", parity_mc_status(rc),
                      diff(cls_second[i], cls_first[i]));
        PARITY_CHECK(cls_second[i] != nullptr);
        printf("%s -> 0x%llx, 0x%llx\n", classes[i].name, u(cls_first[i]), u(cls_second[i]));
    }

    for (size_t i = 0; i < NCLASS; i++) {
        snprintf(label, sizeof(label), "cuMemFreeHost/%s/first", classes[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, cls_first[i]);
        }

        report_free(label, rc);
        snprintf(label, sizeof(label), "cuMemFreeHost/%s/second", classes[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, cls_second[i]);
        }

        report_free(label, rc);
    }

    /* Free order: eight 4 KiB pieces of one block. */
    for (int i = 0; i < PIECES; i++) {
        rc = mc_malloc_host(ctx, KIB(4), &piece[i]);
        PARITY_CHECK(piece[i] != nullptr);
        printf("piece %d -> 0x%llx\n", i, u(piece[i]));
    }

    for (int k = 0; k < PIECES; k++) {
        snprintf(label, sizeof(label), "cuMemFreeHost/4KiB/order/%d", k + 1);
        PARITY_SECTION(label) {
            rc = mc_free(ctx, piece[free_order[k]]);
        }

        report_free(label, rc);
    }

    /* Hole reuse: free two middle pieces, then allocate twice. */
    for (int i = 0; i < 4; i++) {
        rc = mc_malloc_host(ctx, KIB(4), &piece[i]);
        PARITY_CHECK(piece[i] != nullptr);
    }

    PARITY_CHECK(mc_free(ctx, piece[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, piece[2]) == MC_OK);
    PARITY_SECTION("cuMemAllocHost/4KiB/hole/first") {
        rc = mc_malloc_host(ctx, KIB(4), &hole[0]);
    }

    report_ptr("cuMemAllocHost/4KiB/hole/first", rc, hole[0]);
    PARITY_RESULT("cuMemAllocHost/4KiB/hole/first/placement", "%s",
                  reused(hole[0], piece[1], piece[2]));
    PARITY_SECTION("cuMemAllocHost/4KiB/hole/second") {
        rc = mc_malloc_host(ctx, KIB(4), &hole[1]);
    }

    report_ptr("cuMemAllocHost/4KiB/hole/second", rc, hole[1]);
    PARITY_RESULT("cuMemAllocHost/4KiB/hole/second/placement", "%s",
                  reused(hole[1], piece[1], piece[2]));
    printf("hole reuse -> 0x%llx, 0x%llx (freed 0x%llx, 0x%llx)\n", u(hole[0]), u(hole[1]),
           u(piece[1]), u(piece[2]));
    PARITY_CHECK(mc_free(ctx, hole[0]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, hole[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, piece[0]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, piece[3]) == MC_OK);

    /* Granularity: odd sizes in order from a fresh block. */
    for (size_t i = 0; i < NODD; i++) {
        snprintf(label, sizeof(label), "cuMemAllocHost/odd/%zu-%s", i, odd[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_host(ctx, odd[i].bytes, &odd_ptr[i]);
        }

        report_ptr(label, rc, odd_ptr[i]);
        printf("odd %zu %s -> 0x%llx (+0x%llx)\n", i, odd[i].name, u(odd_ptr[i]),
               i ? u(odd_ptr[i]) - u(odd_ptr[i - 1]) : 0ull);
        PARITY_RESULT("cuMemAllocHost/odd/step", "%zu %s step %lld", i, odd[i].name,
                      i ? diff(odd_ptr[i], odd_ptr[i - 1]) : 0ll);
    }

    for (size_t i = 0; i < NODD; i++) {
        void *base = nullptr;
        size_t range = 0;
        mc_status_t rc = mc_mem_get_address_range(ctx, odd_ptr[i], &base, &range);
        PARITY_RESULT("cuMemAllocHost/odd/range", "%zu %s %s base %s size %zu", i, odd[i].name,
                      parity_mc_status(rc), base == odd_ptr[i] ? "the pointer" : "other", range);
        PARITY_CHECK(rc == MC_OK);
        printf("odd %zu %s range -> base 0x%llx size 0x%zx\n", i, odd[i].name, u(base), range);
    }

    for (size_t i = 0; i < NODD; i++) {
        PARITY_CHECK(mc_free(ctx, odd_ptr[i]) == MC_OK);
    }

    /* Split: a 64 KiB hole, then two 4 KiB requests. */
    PARITY_CHECK(mc_malloc_host(ctx, KIB(64), &split[0]) == MC_OK);
    rc = mc_malloc_host(ctx, KIB(4), &split[1]);
    PARITY_CHECK(split[0] != nullptr && split[1] != nullptr);
    PARITY_CHECK(mc_free(ctx, split[0]) == MC_OK);
    PARITY_SECTION("cuMemAllocHost/4KiB/split/first") {
        rc = mc_malloc_host(ctx, KIB(4), &split[2]);
    }

    report_ptr("cuMemAllocHost/4KiB/split/first", rc, split[2]);
    PARITY_RESULT("cuMemAllocHost/4KiB/split/first/placement", "%s",
                  in_hole(split[2], split[0], KIB(64)));
    PARITY_SECTION("cuMemAllocHost/4KiB/split/second") {
        rc = mc_malloc_host(ctx, KIB(4), &split[3]);
    }

    report_ptr("cuMemAllocHost/4KiB/split/second", rc, split[3]);
    PARITY_RESULT("cuMemAllocHost/4KiB/split/second/placement", "%s",
                  in_hole(split[3], split[0], KIB(64)));
    printf("split -> 0x%llx, 0x%llx (hole 0x%llx, 64 KiB; next 0x%llx)\n", u(split[2]), u(split[3]),
           u(split[0]), u(split[1]));
    for (int i = 1; i < 4; i++) {
        PARITY_CHECK(mc_free(ctx, split[i]) == MC_OK);
    }

    PARITY_SECTION("cuMemAllocHost/2MiB+4KiB") {
        rc = mc_malloc_host(ctx, MIB(2) + KIB(4), &large[0]);
    }

    report_ptr("cuMemAllocHost/2MiB+4KiB", rc, large[0]);
    PARITY_SECTION("cuMemAllocHost/4KiB/after-2MiB+4KiB") {
        rc = mc_malloc_host(ctx, KIB(4), &large[1]);
    }

    report_ptr("cuMemAllocHost/4KiB/after-2MiB+4KiB", rc, large[1]);
    printf("large -> 0x%llx, then 4 KiB -> 0x%llx\n", u(large[0]), u(large[1]));
    PARITY_CHECK(mc_free(ctx, large[1]) == MC_OK);
    PARITY_SECTION("cuMemFreeHost/2MiB+4KiB") {
        rc = mc_free(ctx, large[0]);
    }

    report_free("cuMemFreeHost/2MiB+4KiB", rc);
    PARITY_SECTION("cuMemAllocHost/1MiB+4KiB/alone") {
        rc = mc_malloc_host(ctx, MIB(1) + KIB(4), &large[0]);
    }

    report_ptr("cuMemAllocHost/1MiB+4KiB/alone", rc, large[0]);
    PARITY_SECTION("cuMemAllocHost/4KiB/after-1MiB+4KiB") {
        rc = mc_malloc_host(ctx, KIB(4), &large[1]);
    }

    report_ptr("cuMemAllocHost/4KiB/after-1MiB+4KiB", rc, large[1]);
    printf("1MiB+4KiB -> 0x%llx, then 4 KiB -> 0x%llx\n", u(large[0]), u(large[1]));
    PARITY_CHECK(mc_free(ctx, large[1]) == MC_OK);
    PARITY_CHECK(mc_free(ctx, large[0]) == MC_OK);

    {
        void *d[2] = {nullptr, nullptr};
        void *h[2] = {nullptr, nullptr};
        PARITY_SECTION("cuMemAlloc/2MiB/interleave/1") {
            rc = mc_malloc_device(ctx, MIB(2), &d[0]);
        }

        report_ptr("cuMemAlloc/2MiB/interleave/1", rc, d[0]);
        PARITY_SECTION("cuMemAllocHost/2MiB/interleave/2") {
            rc = mc_malloc_host(ctx, MIB(2), &h[0]);
        }

        report_ptr("cuMemAllocHost/2MiB/interleave/2", rc, h[0]);
        PARITY_SECTION("cuMemAlloc/2MiB/interleave/3") {
            rc = mc_malloc_device(ctx, MIB(2), &d[1]);
        }

        report_ptr("cuMemAlloc/2MiB/interleave/3", rc, d[1]);
        PARITY_SECTION("cuMemAllocHost/4KiB/interleave/4") {
            rc = mc_malloc_host(ctx, KIB(4), &h[1]);
        }

        report_ptr("cuMemAllocHost/4KiB/interleave/4", rc, h[1]);
        printf("interleave -> device 0x%llx, host 0x%llx, device 0x%llx, host 4 KiB 0x%llx\n",
               u(d[0]), u(h[0]), u(d[1]), u(h[1]));
        PARITY_CHECK(mc_free(ctx, h[1]) == MC_OK);
        PARITY_CHECK(mc_free(ctx, d[1]) == MC_OK);
        PARITY_CHECK(mc_free(ctx, h[0]) == MC_OK);
        PARITY_CHECK(mc_free(ctx, d[0]) == MC_OK);
    }

    {
        void *wc[4] = {nullptr, nullptr, nullptr, nullptr};
        void *cached = nullptr;

        static const struct {
            const char *label;
            size_t bytes;
        } wcs[] = {
            {"cuMemHostAlloc/writecombined/64KiB/first", KIB(64)},
            {"cuMemHostAlloc/writecombined/64KiB/second", KIB(64)},
            {"cuMemHostAlloc/writecombined/4KiB/after-cached", KIB(4)},
            {"cuMemHostAlloc/writecombined/2MiB+4KiB", MIB(2) + KIB(4)},
        };

        rc = mc_malloc_host(ctx, KIB(4), &cached);
        PARITY_CHECK(cached != nullptr);
        for (int i = 0; i < 4; i++) {
            PARITY_SECTION(wcs[i].label) {
                rc = mc_malloc_host_wc(ctx, wcs[i].bytes, &wc[i]);
            }

            report_ptr(wcs[i].label, rc, wc[i]);
        }

        printf("writecombined -> 64 KiB 0x%llx, 0x%llx, 4 KiB 0x%llx (cached 0x%llx), "
               "2 MiB + 4 KiB 0x%llx\n",
               u(wc[0]), u(wc[1]), u(wc[2]), u(cached), u(wc[3]));
        show_mapping("cuMemHostAlloc/writecombined/live", wc[0]);
        for (int i = 0; i < 4; i++) {
            snprintf(label, sizeof(label), "cuMemFreeHost/writecombined/%d", i + 1);
            PARITY_SECTION(label) {
                rc = mc_free(ctx, wc[i]);
            }

            report_free(label, rc);
        }

        show_mapping("cuMemFreeHost/writecombined/block", wc[0]);
        show_mapping("cuMemFreeHost/writecombined/2MiB+4KiB", wc[3]);
        PARITY_CHECK(mc_free(ctx, cached) == MC_OK);
    }

    {
        mc_stream_t *stream;
        void *src;
        void *dst;
        void *object;
        void *small;
        void *keep;
        mc_status_t before;
        mc_status_t after;

        PARITY_CHECK(mc_stream_create(ctx, &stream) == MC_OK);
        rc = mc_malloc_device(ctx, MIB(1024), &src);
        PARITY_CHECK(rc == MC_OK && src != nullptr);
        rc = mc_malloc_device(ctx, MIB(1024), &dst);
        PARITY_CHECK(rc == MC_OK && dst != nullptr);
        rc = mc_malloc_host(ctx, MIB(64), &object);
        PARITY_CHECK(rc == MC_OK && object != nullptr);
        rc = mc_malloc_host(ctx, KIB(4), &keep);
        PARITY_CHECK(rc == MC_OK && keep != nullptr);
        rc = mc_malloc_host(ctx, KIB(4), &small);
        PARITY_CHECK(rc == MC_OK && small != nullptr);
        for (int i = 0; i < 2; i++) {
            PARITY_CHECK(mc_memcpy_async(ctx, dst, src, MIB(1024), stream) == MC_OK);
            before = mc_stream_query(ctx, stream);
            snprintf(label, sizeof(label), "cuMemFreeHost/unrelated-busy/%s",
                     i == 0 ? "object" : "piece");
            PARITY_SECTION(label) {
                rc = mc_free(ctx, i == 0 ? object : small);
            }

            report_free(label, rc);
            after = mc_stream_query(ctx, stream);
            PARITY_RESULT("cuMemFreeHost/unrelated-busy/stream", "%s %s before, %s after", label,
                          parity_mc_status(before), parity_mc_status(after));
            printf("%s -> stream %s before the free, %s after\n", label, busy(before), busy(after));
            PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
        }

        PARITY_CHECK(mc_free(ctx, keep) == MC_OK);
        PARITY_CHECK(mc_free(ctx, dst) == MC_OK);
        PARITY_CHECK(mc_free(ctx, src) == MC_OK);
        PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
