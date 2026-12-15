/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_advise.mc.c — libmc's twin of mem_advise.c: the same sections, made
 * with libmc's nearest calls.
 *
 *   cuMemAdvise              ->  mc_mem_advise (enums numbered as CUDA's)
 *   cuMemRangeGetAttribute   ->  mc_mem_range_get_attribute
 *   cuMemRangeGetAttributes  ->  mc_mem_range_get_attributes
 *   cuMemAllocManaged        ->  mc_malloc_managed
 *   cuMemAlloc               ->  mc_malloc_device
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MIB(n) ((size_t)(n) << 20)

static mc_ctx_t *ctx;

static void show(const char *label, void *p, size_t n) {
    static const struct {
        const char *name;
        mc_mem_range_attr_t attr;
    } attrs[] = {
        {"read-mostly", MC_MEM_RANGE_ATTR_READ_MOSTLY},
        {"preferred", MC_MEM_RANGE_ATTR_PREFERRED_LOCATION},
        {"pref-type", MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_TYPE},
        {"pref-id", MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_ID},
        {"last-prefetch", MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION},
        {"prefetch-type", MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE},
        {"prefetch-id", MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_ID},
    };

    for (size_t i = 0; i < sizeof(attrs) / sizeof(attrs[0]); i++) {
        int v = 0x5a5a5a5a;
        mc_status_t rc = mc_mem_range_get_attribute(ctx, &v, sizeof(v), attrs[i].attr, p, n);
        PARITY_RESULT(label, "%s %s %d", attrs[i].name, parity_mc_status(rc), v);
    }

    int by[4];
    memset(by, 0x5a, sizeof(by));
    mc_status_t rc =
        mc_mem_range_get_attribute(ctx, by, sizeof(by), MC_MEM_RANGE_ATTR_ACCESSED_BY, p, n);
    PARITY_RESULT(label, "accessed-by %s %d %d %d %d", parity_mc_status(rc), by[0], by[1], by[2],
                  by[3]);
}

/* Whether libmc took the advice; the status itself is printed here. */
static bool advise(const char *label, void *p, size_t n, mc_mem_advise_t advice,
                   mc_mem_location_type_t type, int id) {
    mc_mem_location_t loc = {.type = type, .id = id};
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_advise(ctx, p, n, advice, loc);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    return rc == MC_OK;
}

int main(void) {
    mc_status_t rc;
    void *a;
    void *piece;
    void *neighbour;
    void *device;
    char label[128];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    rc = mc_malloc_managed(ctx, MIB(2), &a);
    PARITY_CHECK(rc == MC_OK && a != nullptr);
    rc = mc_malloc_managed(ctx, 1000, &piece);
    PARITY_CHECK(rc == MC_OK && piece != nullptr);
    rc = mc_malloc_managed(ctx, 1000, &neighbour);
    PARITY_CHECK(rc == MC_OK && neighbour != nullptr);
    rc = mc_malloc_device(ctx, MIB(2), &device);
    PARITY_CHECK(rc == MC_OK && device != nullptr);
    printf("a %p piece %p neighbour %p\n", (void *)a, (void *)piece, (void *)neighbour);
    show("cuMemRangeGetAttribute/fresh", a, MIB(2));

    static const struct {
        const char *name;
        mc_mem_location_type_t type;
        int id;
    } locs[] = {
        {"device", MC_MEM_LOCATION_TYPE_DEVICE, 0},
        {"host", MC_MEM_LOCATION_TYPE_HOST, 0},
        {"host-numa-0", MC_MEM_LOCATION_TYPE_HOST_NUMA, 0},
        {"host-numa-current", MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT, 0},
        {"none", MC_MEM_LOCATION_TYPE_INVALID, 0},
        {"device-7", MC_MEM_LOCATION_TYPE_DEVICE, 7},
    };

    static const struct {
        const char *set;
        const char *unset;
        mc_mem_advise_t set_advice;
        mc_mem_advise_t unset_advice;
    } advices[] = {
        {"set-read-mostly", "unset-read-mostly", MC_MEM_ADVISE_SET_READ_MOSTLY,
         MC_MEM_ADVISE_UNSET_READ_MOSTLY},
        {"set-preferred", "unset-preferred", MC_MEM_ADVISE_SET_PREFERRED_LOCATION,
         MC_MEM_ADVISE_UNSET_PREFERRED_LOCATION},
        {"set-accessed-by", "unset-accessed-by", MC_MEM_ADVISE_SET_ACCESSED_BY,
         MC_MEM_ADVISE_UNSET_ACCESSED_BY},
    };

    for (size_t v = 0; v < sizeof(advices) / sizeof(advices[0]); v++) {
        snprintf(label, sizeof(label), "cuMemAdvise/%s/never-set", advices[v].unset);
        advise(label, a, MIB(2), advices[v].unset_advice, MC_MEM_LOCATION_TYPE_DEVICE, 0);
        for (size_t l = 0; l < sizeof(locs) / sizeof(locs[0]); l++) {
            snprintf(label, sizeof(label), "cuMemAdvise/%s/%s", advices[v].set, locs[l].name);
            if (advise(label, a, MIB(2), advices[v].set_advice, locs[l].type, locs[l].id)) {
                show(label, a, MIB(2));
                snprintf(label, sizeof(label), "cuMemAdvise/%s/%s/repeat", advices[v].set,
                         locs[l].name);
                advise(label, a, MIB(2), advices[v].set_advice, locs[l].type, locs[l].id);
            }

            snprintf(label, sizeof(label), "cuMemAdvise/%s/%s", advices[v].unset, locs[l].name);
            advise(label, a, MIB(2), advices[v].unset_advice, locs[l].type, locs[l].id);
            show(label, a, MIB(2));
        }
    }

    advise("cuMemAdvise/set-preferred/piece", piece, 1000, MC_MEM_ADVISE_SET_PREFERRED_LOCATION,
           MC_MEM_LOCATION_TYPE_DEVICE, 0);
    show("cuMemRangeGetAttribute/piece-after-preferred", piece, 1000);
    show("cuMemRangeGetAttribute/neighbour-after-piece-preferred", neighbour, 1000);
    advise("cuMemAdvise/set-read-mostly/piece+100", (char *)piece + 100, 10,
           MC_MEM_ADVISE_SET_READ_MOSTLY, MC_MEM_LOCATION_TYPE_DEVICE, 0);
    advise("cuMemAdvise/set-accessed-by/first-half", a, MIB(1), MC_MEM_ADVISE_SET_ACCESSED_BY,
           MC_MEM_LOCATION_TYPE_DEVICE, 0);
    show("cuMemRangeGetAttribute/first-half", a, MIB(1));
    show("cuMemRangeGetAttribute/second-half", (char *)a + MIB(1), MIB(1));
    show("cuMemRangeGetAttribute/all-of-a-half-advised", a, MIB(2));
    show("cuMemRangeGetAttribute/piece-and-neighbour", piece,
         (size_t)((char *)neighbour + 1000 - (char *)piece));
    show("cuMemRangeGetAttribute/a-4kib-past-its-end", a, MIB(2) + 4096);
    advise("cuMemAdvise/set-read-mostly/past-end", (char *)a + MIB(2) - 4096, 8192,
           MC_MEM_ADVISE_SET_READ_MOSTLY, MC_MEM_LOCATION_TYPE_DEVICE, 0);
    advise("cuMemAdvise/set-accessed-by/host/first-half", a, MIB(1), MC_MEM_ADVISE_SET_ACCESSED_BY,
           MC_MEM_LOCATION_TYPE_HOST, 0);
    show("cuMemRangeGetAttribute/first-half-device-and-host", a, MIB(1));
    show("cuMemRangeGetAttribute/first-page", a, 1);

    {
        int64_t wide = 0x5a5a5a5a5a5a5a5a;
        int16_t narrow = 0x5a5a;
        int by[2] = {0x5a5a5a5a, 0x5a5a5a5a};
        mc_status_t rc;

        rc = mc_mem_range_get_attribute(ctx, &wide, 8, MC_MEM_RANGE_ATTR_READ_MOSTLY, a, MIB(1));
        PARITY_RESULT("cuMemRangeGetAttribute/size-8/read-mostly", "%s value 0x%llx",
                      parity_mc_status(rc), (unsigned long long)wide);
        rc = mc_mem_range_get_attribute(ctx, &narrow, 2, MC_MEM_RANGE_ATTR_READ_MOSTLY, a, MIB(1));
        PARITY_RESULT("cuMemRangeGetAttribute/size-2/read-mostly", "%s value 0x%x",
                      parity_mc_status(rc), (unsigned)(uint16_t)narrow);
        rc = mc_mem_range_get_attribute(ctx, by, 6, MC_MEM_RANGE_ATTR_ACCESSED_BY, a, MIB(1));
        PARITY_RESULT("cuMemRangeGetAttribute/size-6/accessed-by", "%s [%d %d]",
                      parity_mc_status(rc), by[0], by[1]);
        by[0] = by[1] = 0x5a5a5a5a;
        rc = mc_mem_range_get_attribute(ctx, by, 4, MC_MEM_RANGE_ATTR_ACCESSED_BY, a, MIB(1));
        PARITY_RESULT("cuMemRangeGetAttribute/size-4/accessed-by", "%s [%d %d]",
                      parity_mc_status(rc), by[0], by[1]);
        rc = mc_mem_range_get_attribute(ctx, by, 4, (mc_mem_range_attr_t)99, a, MIB(1));
        PARITY_RESULT("cuMemRangeGetAttribute/attribute-99", "%s", parity_mc_status(rc));
        rc = mc_mem_range_get_attribute(ctx, by, 4, MC_MEM_RANGE_ATTR_READ_MOSTLY, a, 0);
        PARITY_RESULT("cuMemRangeGetAttribute/zero-length", "%s", parity_mc_status(rc));
    }

    advise("cuMemAdvise/set-preferred/device-memory", device, MIB(2),
           MC_MEM_ADVISE_SET_PREFERRED_LOCATION, MC_MEM_LOCATION_TYPE_DEVICE, 0);
    advise("cuMemAdvise/set-preferred/unknown", (void *)0x1000, 4096,
           MC_MEM_ADVISE_SET_PREFERRED_LOCATION, MC_MEM_LOCATION_TYPE_DEVICE, 0);
    advise("cuMemAdvise/set-preferred/zero-length", a, 0, MC_MEM_ADVISE_SET_PREFERRED_LOCATION,
           MC_MEM_LOCATION_TYPE_DEVICE, 0);
    advise("cuMemAdvise/bad-advice", a, MIB(2), (mc_mem_advise_t)99, MC_MEM_LOCATION_TYPE_DEVICE,
           0);
    show("cuMemRangeGetAttribute/device-memory", device, MIB(2));
    show("cuMemRangeGetAttribute/unknown", (void *)0x1000, 4096);

    {
        int rm = -2;
        int pref = -2;
        int by[2] = {-2, -2};
        void *data[3] = {&rm, &pref, by};
        size_t sizes[3] = {sizeof(rm), sizeof(pref), sizeof(by)};
        mc_mem_range_attr_t attrs[3] = {MC_MEM_RANGE_ATTR_READ_MOSTLY,
                                        MC_MEM_RANGE_ATTR_PREFERRED_LOCATION,
                                        MC_MEM_RANGE_ATTR_ACCESSED_BY};
        mc_status_t rc;
        PARITY_SECTION("cuMemRangeGetAttributes/three") {
            rc = mc_mem_range_get_attributes(ctx, data, sizes, attrs, 3, a, MIB(1));
        }

        PARITY_RESULT("cuMemRangeGetAttributes/three",
                      "%s read-mostly %d preferred %d accessed-by [%d %d]", parity_mc_status(rc),
                      rm, pref, by[0], by[1]);
    }

    PARITY_SECTION("cuMemFree/managed/advised") {
        PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    }

    PARITY_CHECK(mc_free(ctx, neighbour) == MC_OK);
    PARITY_CHECK(mc_free(ctx, piece) == MC_OK);
    PARITY_CHECK(mc_free(ctx, device) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
