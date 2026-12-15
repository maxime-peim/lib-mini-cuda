/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_claims_managed.mc.c — libmc's twin of mem_claims_managed.c: the same
 * sections, in the same order, made with libmc's nearest calls.
 *
 *   cuMemAdvise                        ->  mc_mem_advise
 *   cuMemPrefetchAsync                 ->  mc_mem_prefetch
 *   cuMemPrefetchBatchAsync            ->  mc_mem_prefetch_batch
 *   cuMemDiscardBatchAsync             ->  mc_mem_discard_batch
 *   cuMemDiscardAndPrefetchBatchAsync  ->  mc_mem_discard_and_prefetch_batch
 *   cuMemRangeGetAttribute(s)          ->  mc_mem_range_get_attribute(s)
 *   cuMemAllocManaged                  ->  mc_malloc_managed
 *   cuMemAlloc                         ->  mc_malloc_device
 *   cuMemFree                          ->  mc_free
 *   cuMemGetInfo                       ->  mc_mem_get_info
 *   cuMemcpyHtoD / DtoH                ->  mc_memcpy (synchronous)
 *   cuMemcpyDtoDAsync                  ->  mc_memcpy_async
 *   cuStreamSynchronize / cuStreamQuery->  mc_stream_synchronize / mc_stream_query
 *   cuDeviceGetCount                   ->  mc_device_get_count
 *   the second device's context        ->  mc_init_ex with params.device = 1
 *
 * Differences in the call shape, each kept as close as libmc allows:
 *   - libmc's prefetch takes no flags.  The `flags-1` section passes 1 to
 *     mc_mem_prefetch_batch instead, whose flags are reserved and refused
 *     unless 0; the section label is kept.
 *   - Batch pointers are `const void *`, not CUdeviceptr; sizes are the same.
 *   - libmc has no CUmemLocation: mc_mem_location_t with the same type numbers
 *     stands in, and CU_MEM_LOCATION_TYPE_NONE is MC_MEM_LOCATION_TYPE_INVALID.
 *   - There is no current context to switch: the second device's work goes
 *     through its own context, and the first context's calls name it directly.
 */

#define _POSIX_C_SOURCE 200809L

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIB(n) ((size_t)(n) << 20)
#define GIB(n) ((size_t)(n) << 30)
#define PAGE 4096
#define BUSY GIB(1) /* a device-to-device copy long enough to keep a stream busy */
#define PEER GIB(2) /* the copy on the other device */

static mc_ctx_t *ctx;
static mc_stream_t *s;
static size_t zeros[1]; /* the index 0 of a batch, zero from static storage */

static mc_mem_location_t loc(mc_mem_location_type_t t, int id) {
    mc_mem_location_t l = {.type = t, .id = id};

    return l;
}

#define DEV0 loc(MC_MEM_LOCATION_TYPE_DEVICE, 0)
#define HOST0 loc(MC_MEM_LOCATION_TYPE_HOST, 0)

static void *managed(size_t n) {
    void *p = nullptr;

    PARITY_CHECK(mc_malloc_managed(ctx, n, &p) == MC_OK && p != nullptr);
    return p;
}

/* Write v into the first byte of every page, from the CPU. */
static void touch(void *p, size_t n, unsigned char v) {
    for (size_t i = 0; i < n; i += PAGE) {
        ((volatile unsigned char *)p)[i] = v;
    }
}

static int mismatches(const void *p, size_t n, unsigned char v) {
    int bad = 0;

    for (size_t i = 0; i < n; i += PAGE) {
        bad += ((volatile unsigned char *)p)[i] != v;
    }

    return bad;
}

/* A range attribute as an int; *rc gets the call's status. */
static int attr(const void *p, size_t n, mc_mem_range_attr_t a, mc_status_t *rc) {
    int v = 0x5a5a5a5a;

    *rc = mc_mem_range_get_attribute(ctx, &v, sizeof(v), a, p, n);
    return v;
}

static int last_loc(const void *p, size_t n) {
    mc_status_t rc;
    int v = attr(p, n, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION, &rc);

    return rc == MC_OK ? v : -100;
}

static void show_last(const char *label, const void *p, size_t n) {
    mc_status_t r0;
    mc_status_t r1;
    mc_status_t r2;
    int l = attr(p, n, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION, &r0);
    int type = attr(p, n, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE, &r1);
    int id = attr(p, n, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_ID, &r2);

    PARITY_RESULT(label, "last %s %d; type %s %d; id %s %d", parity_mc_status(r0), l,
                  parity_mc_status(r1), type, parity_mc_status(r2), id);
}

static mc_status_t advise(const char *label, const void *p, size_t n, mc_mem_advise_t a,
                          mc_mem_location_t l) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_advise(ctx, p, n, a, l);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    return rc;
}

static mc_status_t prefetch(const char *label, const void *p, size_t n, mc_mem_location_t l,
                            mc_stream_t *st) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_prefetch(ctx, p, n, l, st);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    return rc;
}

static void sync(const char *label, mc_stream_t *st) {
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_stream_synchronize(ctx, st) == MC_OK);
    }
}

static mc_status_t pbatch(const char *label, const void *const *p, const size_t *n, size_t count,
                          mc_mem_location_t *locs, const size_t *idx, size_t nlocs,
                          unsigned long long flags, mc_stream_t *st) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_prefetch_batch(ctx, p, n, count, locs, idx, nlocs, flags, st);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    return rc;
}

static mc_status_t dbatch(const char *label, const void *const *p, const size_t *n, size_t count,
                          unsigned long long flags, mc_stream_t *st) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_discard_batch(ctx, p, n, count, flags, st);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    return rc;
}

static mc_status_t dpbatch(const char *label, const void *const *p, const size_t *n, size_t count,
                           mc_mem_location_t *locs, const size_t *idx, size_t nlocs,
                           unsigned long long flags, mc_stream_t *st) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_discard_and_prefetch_batch(ctx, p, n, count, locs, idx, nlocs, flags, st);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    return rc;
}

/* Advise each location type on accessed-by, and the unset of preferred
 * location at each, on fresh 2 MiB managed ranges. */
static void accessed_by_locations(void) {
    void *a;

    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-accessed-by/device-0", a, MIB(2), MC_MEM_ADVISE_SET_ACCESSED_BY,
                 DEV0);
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-accessed-by/host", a, MIB(2), MC_MEM_ADVISE_SET_ACCESSED_BY,
                 HOST0);
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-accessed-by/host-numa-0", a, MIB(2),
                 MC_MEM_ADVISE_SET_ACCESSED_BY, loc(MC_MEM_LOCATION_TYPE_HOST_NUMA, 0));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-accessed-by/host-numa-current", a, MIB(2),
                 MC_MEM_ADVISE_SET_ACCESSED_BY, loc(MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT, 0));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-accessed-by/none", a, MIB(2), MC_MEM_ADVISE_SET_ACCESSED_BY,
                 loc(MC_MEM_LOCATION_TYPE_INVALID, 0));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-accessed-by/device-7", a, MIB(2), MC_MEM_ADVISE_SET_ACCESSED_BY,
                 loc(MC_MEM_LOCATION_TYPE_DEVICE, 7));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-accessed-by/device-2", a, MIB(2), MC_MEM_ADVISE_SET_ACCESSED_BY,
                 loc(MC_MEM_LOCATION_TYPE_DEVICE, 2));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-accessed-by/device-minus-1", a, MIB(2),
                 MC_MEM_ADVISE_SET_ACCESSED_BY, loc(MC_MEM_LOCATION_TYPE_DEVICE, -1));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-preferred/device-2", a, MIB(2),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, loc(MC_MEM_LOCATION_TYPE_DEVICE, 2));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Unset ignores its location: set preferred, then unset at each. */
    mc_mem_location_t other[] = {
        loc(MC_MEM_LOCATION_TYPE_DEVICE, 7),
        loc(MC_MEM_LOCATION_TYPE_HOST, 0),
        loc(MC_MEM_LOCATION_TYPE_INVALID, 0),
        loc(MC_MEM_LOCATION_TYPE_HOST_NUMA, 0),
    };
    static const char *names[] = {"device-7", "host", "none", "host-numa-0"};
    static const char *labels[] = {
        "cuMemAdvise/unset-preferred/device-7", "cuMemAdvise/unset-preferred/host",
        "cuMemAdvise/unset-preferred/none", "cuMemAdvise/unset-preferred/host-numa-0"};
    for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
        mc_status_t rc;
        mc_status_t ra;
        int pref;

        a = managed(MIB(2));
        PARITY_CHECK(mc_mem_advise(ctx, a, MIB(2), MC_MEM_ADVISE_SET_PREFERRED_LOCATION, DEV0) ==
                     MC_OK);
        (void)advise(labels[i], a, MIB(2), MC_MEM_ADVISE_UNSET_PREFERRED_LOCATION, other[i]);
        pref = attr(a, MIB(2), MC_MEM_RANGE_ATTR_PREFERRED_LOCATION, &ra);
        rc = ra;
        PARITY_RESULT(labels[i], "after-unset %s preferred %d (%s)", parity_mc_status(rc), pref,
                      names[i]);
        PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    }
}

int main(void) {
    mc_status_t rc;
    void *a;
    const void *p[4];
    size_t n[4] = {MIB(2), MIB(2), MIB(2), MIB(2)};
    int count;
    mc_ctx_t *ctx1 = nullptr;
    mc_stream_t *s1 = nullptr;
    void *b0 = nullptr;
    void *b1 = nullptr;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&count) == MC_OK);
    printf("devices %d\n", count);

    accessed_by_locations();

    /* cuMemAdvise: a device ordinal out of range, and a preferred location
     * that no migration follows at the advise. */
    a = managed(MIB(2));
    (void)advise("cuMemAdvise/set-preferred/device-7", a, MIB(2),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, loc(MC_MEM_LOCATION_TYPE_DEVICE, 7));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    (void)advise("cuMemAdvise/set-preferred/then-prefetch", a, MIB(4),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, DEV0);
    show_last("cuMemAdvise/set-preferred/then-prefetch/before", a, MIB(4));
    (void)prefetch("cuMemPrefetchAsync/preferred-device-then-host", a, MIB(4), HOST0, s);
    sync("cuStreamSynchronize/preferred-device-then-host", s);
    show_last("cuMemPrefetchAsync/preferred-device-then-host/after", a, MIB(4));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* cuMemPrefetchAsync: the destination and the page rounding. */
    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    (void)prefetch("cuMemPrefetchAsync/gpu", a, MIB(4), DEV0, s);
    sync("cuStreamSynchronize/gpu", s);
    show_last("cuMemPrefetchAsync/gpu", a, MIB(4));
    (void)prefetch("cuMemPrefetchAsync/host", a, MIB(4), HOST0, s);
    sync("cuStreamSynchronize/host", s);
    show_last("cuMemPrefetchAsync/host", a, MIB(4));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* The location id of a host or NUMA destination: the id is reported, or
     * not. */
    a = managed(MIB(2));
    touch(a, MIB(2), 1);
    (void)prefetch("cuMemPrefetchAsync/host/id-0", a, MIB(2), loc(MC_MEM_LOCATION_TYPE_HOST, 0), s);
    sync("cuStreamSynchronize/host-id-0", s);
    show_last("cuMemPrefetchAsync/host/id-0/attr", a, MIB(2));
    (void)prefetch("cuMemPrefetchAsync/host/id-5", a, MIB(2), loc(MC_MEM_LOCATION_TYPE_HOST, 5), s);
    sync("cuStreamSynchronize/host-id-5", s);
    show_last("cuMemPrefetchAsync/host/id-5", a, MIB(2));
    (void)prefetch("cuMemPrefetchAsync/host-numa-current/id-9", a, MIB(2),
                   loc(MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT, 9), s);
    sync("cuStreamSynchronize/host-numa-current-id-9", s);
    show_last("cuMemPrefetchAsync/host-numa-current/id-9/attr", a, MIB(2));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    touch(a, MIB(2), 1);
    (void)prefetch("cuMemPrefetchAsync/host-numa-current/id-0", a, MIB(2),
                   loc(MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT, 0), s);
    sync("cuStreamSynchronize/host-numa-current-id-0", s);
    show_last("cuMemPrefetchAsync/host-numa-current/id-0/attr", a, MIB(2));
    (void)prefetch("cuMemPrefetchAsync/host-numa-current/id-5", a, MIB(2),
                   loc(MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT, 5), s);
    sync("cuStreamSynchronize/host-numa-current-id-5", s);
    show_last("cuMemPrefetchAsync/host-numa-current/id-5/attr", a, MIB(2));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Page rounding: a 10-byte piece inside page 0, and a piece crossing the
     * end of page 2. */
    a = managed(MIB(2));
    touch(a, MIB(2), 1);
    (void)prefetch("cuMemPrefetchAsync/page-round/prefetch", (char *)a + 100, 10, DEV0, s);
    sync("cuStreamSynchronize/page-round-first", s);
    show_last("cuMemPrefetchAsync/page-round/first-page", a, 1);
    show_last("cuMemPrefetchAsync/page-round/next-page", (char *)a + PAGE, 1);
    (void)prefetch("cuMemPrefetchAsync/page-round/crossing", (char *)a + 2 * PAGE + 4000, 200, DEV0,
                   s);
    sync("cuStreamSynchronize/page-round-crossing", s);
    show_last("cuMemPrefetchAsync/page-round/crossing/page-2", (char *)a + 2 * PAGE, 1);
    show_last("cuMemPrefetchAsync/page-round/crossing/page-3", (char *)a + 3 * PAGE, 1);
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* An untouched range: populated and mapped on the destination. */
    a = managed(MIB(4));
    (void)prefetch("cuMemPrefetchAsync/unpopulated", a, MIB(4), DEV0, s);
    sync("cuStreamSynchronize/unpopulated", s);
    show_last("cuMemPrefetchAsync/unpopulated", a, MIB(4));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* A subset advised with a preferred host location is still migrated. */
    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    (void)advise("cuMemAdvise/set-preferred/subset-host", a, MIB(2),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, HOST0);
    (void)prefetch("cuMemPrefetchAsync/subset-preferred-host", a, MIB(4), DEV0, s);
    sync("cuStreamSynchronize/subset-preferred-host", s);
    show_last("cuMemPrefetchAsync/subset-preferred-host/migrated", a, MIB(2));
    {
        mc_status_t ra;
        int pref = attr(a, MIB(2), MC_MEM_RANGE_ATTR_PREFERRED_LOCATION, &ra);

        PARITY_RESULT("cuMemPrefetchAsync/subset-preferred-host/preferred-kept", "%s %d",
                      parity_mc_status(ra), pref);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Flags must be zero.  libmc's prefetch has no flags argument, so the
     * flags-1 case goes to the batch call, whose reserved flags it checks. */
    a = managed(MIB(2));
    (void)prefetch("cuMemPrefetchAsync/flags-0", a, MIB(2), DEV0, s);
    {
        const void *one[] = {a};
        size_t one_n[] = {MIB(2)};
        mc_mem_location_t gpu[] = {DEV0};
        const size_t *idx0 = zeros;

        (void)pbatch("cuMemPrefetchAsync/flags-1", one, one_n, 1, gpu, idx0, 1, 1, s);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Eviction under device memory pressure.  Free memory is read first; the
     * cuMemAlloc memory is kept, the managed memory may be moved to the host. */
    {
        size_t freeb;
        size_t totb;
        /* libmc's copies take only libmc's allocations, so the host buffers
         * are mc_malloc_host (libcuda's copy takes pageable memory). */
        unsigned char *buf = nullptr;
        unsigned char *back = nullptr;
        PARITY_CHECK(mc_malloc_host(ctx, MIB(1), (void **)&buf) == MC_OK);
        PARITY_CHECK(mc_malloc_host(ctx, MIB(1), (void **)&back) == MC_OK);

        PARITY_CHECK(mc_mem_get_info(ctx, &freeb, &totb) == MC_OK);
        printf("memory free %zu total %zu\n", freeb, totb);
        PARITY_CHECK(freeb > GIB(14));

        memset(buf, 0xc3, MIB(1));
        PARITY_CHECK(freeb > GIB(4));

        void *hog = nullptr;
        PARITY_CHECK(mc_malloc_device(ctx, freeb - GIB(1), &hog) == MC_OK);
        PARITY_CHECK(mc_memcpy(ctx, hog, buf, MIB(1)) == MC_OK);
        a = managed(GIB(2));
        touch(a, GIB(2), 2);
        rc = prefetch("cuMemPrefetchAsync/evict/cuMemAlloc-kept", a, GIB(2), DEV0, s);
        sync("cuStreamSynchronize/evict-kept", s);
        memset(back, 0, MIB(1));
        PARITY_CHECK(mc_memcpy(ctx, back, hog, MIB(1)) == MC_OK);
        int bad = 0;
        for (size_t i = 0; i < MIB(1); i++) {
            bad += back[i] != 0xc3;
        }

        PARITY_RESULT("cuMemPrefetchAsync/evict/cuMemAlloc-kept/intact", "%s %d mismatches of %d",
                      parity_mc_status(rc), bad, (int)MIB(1));
        size_t freeafter;
        PARITY_CHECK(mc_mem_get_info(ctx, &freeafter, &totb) == MC_OK);
        printf("cuMemPrefetchAsync/evict/cuMemAlloc-kept -> free after %zu\n", freeafter);
        PARITY_CHECK(mc_free(ctx, a) == MC_OK);
        PARITY_CHECK(mc_free(ctx, hog) == MC_OK);

        /* Managed memory filling the device, then more managed memory.  Fixed
         * sizes, so the export is the same on any board: the first range
         * fills 12 GiB of the ~14 GiB free, the second needs 4 GiB. */
        size_t fill = GIB(12);
        void *m1 = managed(fill);
        touch(m1, fill, 0x3c);
        (void)prefetch("cuMemPrefetchAsync/evict/managed-first", m1, fill, DEV0, s);
        sync("cuStreamSynchronize/evict-first", s);
        void *m2 = managed(GIB(4));
        touch(m2, GIB(4), 0x77);
        rc = prefetch("cuMemPrefetchAsync/evict/managed-second", m2, GIB(4), DEV0, s);
        sync("cuStreamSynchronize/evict-second", s);
        int bad1 = mismatches(m1, fill, 0x3c);

        PARITY_RESULT("cuMemPrefetchAsync/evict/managed-intact", "%s %d mismatches",
                      parity_mc_status(rc), bad1);
        show_last("cuMemPrefetchAsync/evict/managed-first/after", m1, fill);
        PARITY_CHECK(mc_free(ctx, m2) == MC_OK);
        PARITY_CHECK(mc_free(ctx, m1) == MC_OK);
        PARITY_CHECK(mc_free(ctx, buf) == MC_OK);
        PARITY_CHECK(mc_free(ctx, back) == MC_OK);
    }

    /* Another device's busy stream: the prefetch on device 0 returns while
     * device 1's copy is still running.  libmc's context is one device, so
     * device 1 gets a context of its own. */
    if (count >= 2) {
        mc_init_params_t params = {
            .size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES, .device = 1};

        PARITY_CHECK(mc_init_ex(&ctx1, &params) == MC_OK);
        PARITY_CHECK(mc_stream_create(ctx1, &s1) == MC_OK);
        PARITY_CHECK(mc_malloc_device(ctx1, PEER, &b0) == MC_OK);
        PARITY_CHECK(mc_malloc_device(ctx1, PEER, &b1) == MC_OK);
        PARITY_SECTION("cuMemcpyDtoDAsync/peer-busy") {
            PARITY_CHECK(mc_memcpy_async(ctx1, b1, b0, PEER, s1) == MC_OK);
        }

        a = managed(MIB(4));
        touch(a, MIB(4), 4);
        (void)prefetch("cuMemPrefetchAsync/other-device-busy", a, MIB(4), DEV0, s);
        rc = mc_stream_query(ctx1, s1);
        PARITY_RESULT("cuMemPrefetchAsync/other-device-busy/peer-stream", "%s",
                      parity_mc_status(rc));
        PARITY_CHECK(mc_stream_synchronize(ctx1, s1) == MC_OK);
        PARITY_CHECK(mc_free(ctx, a) == MC_OK);
        PARITY_CHECK(mc_free(ctx1, b0) == MC_OK);
        PARITY_CHECK(mc_free(ctx1, b1) == MC_OK);
        PARITY_CHECK(mc_stream_destroy(ctx1, s1) == MC_OK);
        PARITY_CHECK(mc_fini(ctx1) == MC_OK);
    } else {
        printf("single device: the other-device case is not run\n");
    }

    /* cuMemPrefetchBatchAsync. */
    a = managed(MIB(8));
    touch(a, MIB(8), 1);
    for (int i = 0; i < 4; i++) {
        p[i] = (char *)a + (size_t)i * MIB(2);
    }

    {
        const void *one[] = {p[0]};
        size_t one_n = MIB(2);
        const size_t *idx0 = zeros;
        mc_mem_location_t gpu[] = {DEV0};

        (void)pbatch("cuMemPrefetchBatchAsync/one", one, &one_n, 1, gpu, idx0, 1, 0, s);
        sync("cuStreamSynchronize/batch-one", s);
        PARITY_RESULT("cuMemPrefetchBatchAsync/one/attr", "last %d", last_loc(one[0], one_n));
    }

    {
        const void *three[3] = {p[0], p[1], p[2]};
        size_t three_n[3] = {MIB(2), MIB(2), MIB(2)};
        const size_t *idx0 = zeros;
        mc_mem_location_t gpu[] = {DEV0};

        (void)pbatch("cuMemPrefetchBatchAsync/three", three, three_n, 3, gpu, idx0, 1, 0, s);
        sync("cuStreamSynchronize/batch-three", s);
        PARITY_RESULT("cuMemPrefetchBatchAsync/three/attr", "last %d %d %d", last_loc(p[0], MIB(2)),
                      last_loc(p[1], MIB(2)), last_loc(p[2], MIB(2)));
    }

    /* Locations by index: 0,1 to the GPU and 2,3 to the host. */
    {
        size_t idx[] = {0, 2};
        mc_mem_location_t locs[] = {DEV0, HOST0};

        (void)pbatch("cuMemPrefetchBatchAsync/idx-map", p, n, 4, locs, idx, 2, 0, s);
        sync("cuStreamSynchronize/batch-idx-map", s);
        PARITY_RESULT("cuMemPrefetchBatchAsync/idx-map/attr", "last %d %d %d %d",
                      last_loc(p[0], MIB(2)), last_loc(p[1], MIB(2)), last_loc(p[2], MIB(2)),
                      last_loc(p[3], MIB(2)));
    }

    a = managed(MIB(8));
    touch(a, MIB(8), 1);
    for (int i = 0; i < 4; i++) {
        p[i] = (char *)a + (size_t)i * MIB(2);
    }

    {
        const size_t *idx = zeros;
        mc_mem_location_t locs[] = {DEV0, HOST0};

        (void)pbatch("cuMemPrefetchBatchAsync/count-covers", p, n, 2, locs, idx, 1, 0, s);
        sync("cuStreamSynchronize/batch-count-covers", s);
        PARITY_RESULT("cuMemPrefetchBatchAsync/count-covers/attr", "last %d %d %d %d",
                      last_loc(p[0], MIB(2)), last_loc(p[1], MIB(2)), last_loc(p[2], MIB(2)),
                      last_loc(p[3], MIB(2)));
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* A batch of one range with a preferred host subset: the same as
     * cuMemPrefetchAsync. */
    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    (void)advise("cuMemAdvise/set-preferred/batch-subset", a, MIB(2),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, HOST0);
    {
        const void *q[] = {a};
        size_t qn[] = {MIB(4)};
        const size_t *idx0 = zeros;
        mc_mem_location_t gpu[] = {DEV0};

        (void)pbatch("cuMemPrefetchBatchAsync/semantics", q, qn, 1, gpu, idx0, 1, 0, s);
        sync("cuStreamSynchronize/batch-semantics", s);
        mc_status_t ra;
        int pref = attr(a, MIB(2), MC_MEM_RANGE_ATTR_PREFERRED_LOCATION, &ra);
        PARITY_RESULT("cuMemPrefetchBatchAsync/semantics/attr", "last %d preferred %s %d",
                      last_loc(a, MIB(2)), parity_mc_status(ra), pref);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* cuMemDiscardBatchAsync. */
    a = managed(MIB(2));
    touch(a, MIB(2), 0x5a);
    {
        const void *q[] = {a};
        size_t qn[] = {MIB(2)};
        (void)dbatch("cuMemDiscardBatchAsync/one", q, qn, 1, 0, s);
        sync("cuStreamSynchronize/discard-one", s);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* cuMemDiscardAndPrefetchBatchAsync. */
    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    {
        const void *q[2] = {a, (char *)a + MIB(2)};
        size_t qn[2] = {MIB(2), MIB(2)};
        const size_t *idx0 = zeros;
        mc_mem_location_t gpu[] = {DEV0};

        (void)dpbatch("cuMemDiscardAndPrefetchBatchAsync/same-as-two-calls/combined", q, qn, 2, gpu,
                      idx0, 1, 0, s);
        sync("cuStreamSynchronize/dp-combined", s);
        PARITY_RESULT("cuMemDiscardAndPrefetchBatchAsync/same-as-two-calls/combined/attr",
                      "last %d %d", last_loc(a, MIB(2)), last_loc((char *)a + MIB(2), MIB(2)));
    }

    {
        const void *q[2] = {(char *)a + MIB(2), a};
        size_t qn[2] = {MIB(2), MIB(2)};
        const size_t *idx0 = zeros;
        mc_mem_location_t gpu[] = {DEV0};

        (void)dbatch("cuMemDiscardBatchAsync/paired", q, qn, 2, 0, s);
        (void)pbatch("cuMemPrefetchBatchAsync/paired", q, qn, 2, gpu, idx0, 1, 0, s);
        sync("cuStreamSynchronize/dp-paired", s);
        PARITY_RESULT("cuMemDiscardAndPrefetchBatchAsync/same-as-two-calls/paired/attr",
                      "last %d %d", last_loc(a, MIB(2)), last_loc((char *)a + MIB(2), MIB(2)));
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Locations by index: 0 the GPU, 1..2 the host, 3 the GPU. */
    a = managed(MIB(8));
    touch(a, MIB(8), 1);
    {
        const void *q[4] = {a, (char *)a + MIB(2), (char *)a + MIB(4), (char *)a + MIB(6)};
        size_t qn[4] = {MIB(2), MIB(2), MIB(2), MIB(2)};
        size_t idx[] = {0, 1, 3};
        mc_mem_location_t locs[] = {DEV0, HOST0, DEV0};

        (void)dpbatch("cuMemDiscardAndPrefetchBatchAsync/idx-map", q, qn, 4, locs, idx, 3, 0, s);
        sync("cuStreamSynchronize/dp-idx-map", s);
        PARITY_RESULT("cuMemDiscardAndPrefetchBatchAsync/idx-map/attr", "last %d %d %d %d",
                      last_loc(q[0], MIB(2)), last_loc(q[1], MIB(2)), last_loc(q[2], MIB(2)),
                      last_loc(q[3], MIB(2)));
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Index and count checks, two ranges each. */
    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    {
        const void *q[2] = {a, (char *)a + MIB(2)};
        size_t qn[2] = {MIB(2), MIB(2)};
        mc_mem_location_t locs[] = {DEV0, HOST0, DEV0};
        size_t first1[] = {1};
        size_t repeat[] = {0, 0};
        size_t past[] = {0, 2};
        size_t three[] = {0, 1, 1};

        (void)dpbatch("cuMemDiscardAndPrefetchBatchAsync/idx-first-1", q, qn, 2, locs, first1, 1, 0,
                      s);
        (void)dpbatch("cuMemDiscardAndPrefetchBatchAsync/idx-past-count", q, qn, 2, locs, past, 2,
                      0, s);
        (void)dpbatch("cuMemDiscardAndPrefetchBatchAsync/nlocs-past-count", q, qn, 2, locs, three,
                      3, 0, s);
        (void)dpbatch("cuMemDiscardAndPrefetchBatchAsync/flags", q, qn, 2, locs, repeat, 1, 1, s);
        (void)dpbatch("cuMemDiscardAndPrefetchBatchAsync/null-stream", q, qn, 2, locs, repeat, 1, 0,
                      nullptr);
        sync("cuStreamSynchronize/dp-checks", s);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    {
        const void *q[2] = {a, (char *)a + MIB(2)};
        size_t qn[2] = {MIB(2), MIB(2)};
        mc_mem_location_t locs[] = {DEV0, HOST0};
        size_t repeat[] = {0, 0};

        (void)dpbatch("cuMemDiscardAndPrefetchBatchAsync/idx-repeat", q, qn, 2, locs, repeat, 2, 0,
                      s);
        sync("cuStreamSynchronize/dp-idx-repeat", s);
        PARITY_RESULT("cuMemDiscardAndPrefetchBatchAsync/idx-repeat/attr", "last %d %d",
                      last_loc(a, MIB(2)), last_loc((char *)a + MIB(2), MIB(2)));
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* cuMemRangeGetAttribute. */
    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    (void)advise("cuMemAdvise/set-read-mostly/whole", a, MIB(4), MC_MEM_ADVISE_SET_READ_MOSTLY,
                 DEV0);
    {
        mc_status_t rc2;
        int v = attr(a, MIB(4), MC_MEM_RANGE_ATTR_READ_MOSTLY, &rc2);
        PARITY_RESULT("cuMemRangeGetAttribute/read-mostly", "%s %d", parity_mc_status(rc2), v);
        v = attr(a, MIB(2), MC_MEM_RANGE_ATTR_READ_MOSTLY, &rc2);
        PARITY_RESULT("cuMemRangeGetAttribute/read-mostly/half", "%s %d", parity_mc_status(rc2), v);
        (void)advise("cuMemAdvise/unset-read-mostly/whole", a, MIB(4),
                     MC_MEM_ADVISE_UNSET_READ_MOSTLY, DEV0);
        v = attr(a, MIB(4), MC_MEM_RANGE_ATTR_READ_MOSTLY, &rc2);
        PARITY_RESULT("cuMemRangeGetAttribute/read-mostly/unset", "%s %d", parity_mc_status(rc2),
                      v);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(4));
    (void)advise("cuMemAdvise/set-read-mostly/first-half", a, MIB(2), MC_MEM_ADVISE_SET_READ_MOSTLY,
                 DEV0);
    {
        mc_status_t rc2;
        int v = attr(a, MIB(4), MC_MEM_RANGE_ATTR_READ_MOSTLY, &rc2);
        PARITY_RESULT("cuMemRangeGetAttribute/read-mostly/partial", "%s %d", parity_mc_status(rc2),
                      v);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Preferred location: all device, mixed, and some with none. */
    a = managed(MIB(4));
    (void)advise("cuMemAdvise/set-preferred/whole-device", a, MIB(4),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, DEV0);
    {
        mc_status_t rc2;
        int v = attr(a, MIB(4), MC_MEM_RANGE_ATTR_PREFERRED_LOCATION, &rc2);
        PARITY_RESULT("cuMemRangeGetAttribute/preferred-location", "%s %d", parity_mc_status(rc2),
                      v);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(4));
    (void)advise("cuMemAdvise/set-preferred/mixed-first", a, MIB(2),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, DEV0);
    (void)advise("cuMemAdvise/set-preferred/mixed-second", (char *)a + MIB(2), MIB(2),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, HOST0);
    {
        mc_status_t rc2;
        int v = attr(a, MIB(4), MC_MEM_RANGE_ATTR_PREFERRED_LOCATION, &rc2);
        PARITY_RESULT("cuMemRangeGetAttribute/preferred-location/mixed", "%s %d",
                      parity_mc_status(rc2), v);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(4));
    (void)advise("cuMemAdvise/set-preferred/none-on-part", a, MIB(2),
                 MC_MEM_ADVISE_SET_PREFERRED_LOCATION, DEV0);
    {
        mc_status_t rc2;
        int v = attr(a, MIB(4), MC_MEM_RANGE_ATTR_PREFERRED_LOCATION, &rc2);
        PARITY_RESULT("cuMemRangeGetAttribute/preferred-location/none-on-part", "%s %d",
                      parity_mc_status(rc2), v);
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Last prefetch location: whole, never, and mixed. */
    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    (void)prefetch("cuMemPrefetchAsync/last-whole", a, MIB(4), DEV0, s);
    sync("cuStreamSynchronize/last-whole", s);
    show_last("cuMemRangeGetAttribute/last-prefetch/whole", a, MIB(4));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(4));
    show_last("cuMemRangeGetAttribute/last-prefetch/never", a, MIB(4));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(4));
    touch(a, MIB(4), 1);
    (void)prefetch("cuMemPrefetchAsync/last-mixed-first", a, MIB(2), DEV0, s);
    (void)prefetch("cuMemPrefetchAsync/last-mixed-second", (char *)a + MIB(2), MIB(2), HOST0, s);
    sync("cuStreamSynchronize/last-mixed", s);
    show_last("cuMemRangeGetAttribute/last-prefetch/mixed", a, MIB(4));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* Location type and id, per destination kind. */
    a = managed(MIB(2));
    touch(a, MIB(2), 1);
    (void)prefetch("cuMemPrefetchAsync/type-device", a, MIB(2), DEV0, s);
    sync("cuStreamSynchronize/type-device", s);
    show_last("cuMemRangeGetAttribute/last-prefetch-type/device", a, MIB(2));
    (void)prefetch("cuMemPrefetchAsync/type-host", a, MIB(2), HOST0, s);
    sync("cuStreamSynchronize/type-host", s);
    show_last("cuMemRangeGetAttribute/last-prefetch-type/host", a, MIB(2));
    (void)prefetch("cuMemPrefetchAsync/type-host-numa", a, MIB(2),
                   loc(MC_MEM_LOCATION_TYPE_HOST_NUMA, 0), s);
    sync("cuStreamSynchronize/type-host-numa", s);
    show_last("cuMemRangeGetAttribute/last-prefetch-type/host-numa", a, MIB(2));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);
    a = managed(MIB(2));
    show_last("cuMemRangeGetAttribute/last-prefetch-type/never", a, MIB(2));
    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    /* An ACCESSED_BY device the advise refused. */
    a = managed(MIB(2));
    {
        mc_status_t ra;
        int v = attr(a, MIB(2), MC_MEM_RANGE_ATTR_ACCESSED_BY, &ra);
        (void)v;
        PARITY_RESULT("cuMemRangeGetAttribute/accessed-by/fresh", "%s", parity_mc_status(ra));
    }

    PARITY_CHECK(mc_free(ctx, a) == MC_OK);

    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
