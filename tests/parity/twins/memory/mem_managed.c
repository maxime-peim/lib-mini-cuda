/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_managed.c — libmc's twin of research's memory/mem_managed: the same
 * sections, made with libmc's nearest calls.
 *
 *   cuMemAllocManaged          ->  mc_malloc_managed
 *   cuMemAdvise                ->  mc_mem_advise
 *   cuMemRangeGetAttribute(s)  ->  mc_mem_range_get_attribute(s)
 *   cuMemPrefetchAsync         ->  mc_mem_prefetch
 *   cuMemPrefetchBatchAsync    ->  mc_mem_prefetch_batch
 *   cuMemDiscardBatchAsync     ->  mc_mem_discard_batch
 *   cuMemDiscardAndPrefetchBatchAsync -> mc_mem_discard_and_prefetch_batch
 *   cuMemFree                  ->  mc_free
 *
 * cuMemBatchDecompressAsync has no libmc call: libmc has no hardware
 * decompression engine, so its section makes nothing, as the empty-batch
 * call makes nothing in libcuda's trace.  The NOT_SUPPORTED it returns is
 * printed by the probe only, and is not compared.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>

#define MIB(n) ((size_t)(n) << 20)

static const mc_mem_location_t device0 = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};
static const mc_mem_location_t host0 = {.type = MC_MEM_LOCATION_TYPE_HOST, .id = 0};

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *stream;
    void *managed[2];
    mc_status_t rc;
    int preferred = -1;
    int read_mostly = -1;
    int last_loc_type = -1;
    int host_pref_type = -1;
    size_t loc_starts[1];
    loc_starts[0] = 0;
    void *batch_ptr[1];
    size_t batch_size[1];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &stream) == MC_OK);

    PARITY_SECTION("cuMemAllocManaged/2MiB/first") {
        rc = mc_malloc_managed(ctx, MIB(2), &managed[0]);
    }

    PARITY_CHECK(rc == MC_OK && managed[0] != nullptr);
    PARITY_SECTION("cuMemAllocManaged/2MiB/second") {
        rc = mc_malloc_managed(ctx, MIB(2), &managed[1]);
    }

    PARITY_CHECK(rc == MC_OK && managed[1] != nullptr);
    printf("cuMemAllocManaged -> %p, %p\n", managed[0], managed[1]);

    PARITY_SECTION("cuMemAdvise/preferred-gpu") {
        rc = mc_mem_advise(ctx, managed[0], MIB(2), MC_MEM_ADVISE_SET_PREFERRED_LOCATION, device0);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_SECTION("cuMemAdvise/preferred-gpu/repeat") {
        rc = mc_mem_advise(ctx, managed[0], MIB(2), MC_MEM_ADVISE_SET_PREFERRED_LOCATION, device0);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_SECTION("cuMemAdvise/accessed-by-gpu") {
        rc = mc_mem_advise(ctx, managed[0], MIB(2), MC_MEM_ADVISE_SET_ACCESSED_BY, device0);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_SECTION("cuMemAdvise/read-mostly") {
        rc = mc_mem_advise(ctx, managed[0], MIB(2), MC_MEM_ADVISE_SET_READ_MOSTLY, device0);
    }

    PARITY_CHECK(rc == MC_OK);

    PARITY_SECTION("cuMemRangeGetAttribute/preferred-location") {
        rc = mc_mem_range_get_attribute(ctx, &preferred, sizeof(preferred),
                                        MC_MEM_RANGE_ATTR_PREFERRED_LOCATION, managed[0], MIB(2));
    }

    PARITY_CHECK(rc == MC_OK);
    printf("preferred location -> %d\n", preferred);
    PARITY_SECTION("cuMemRangeGetAttribute/read-mostly") {
        rc = mc_mem_range_get_attribute(ctx, &read_mostly, sizeof(read_mostly),
                                        MC_MEM_RANGE_ATTR_READ_MOSTLY, managed[0], MIB(2));
    }

    PARITY_CHECK(rc == MC_OK);
    printf("read mostly -> %d\n", read_mostly);

    {
        void *data[3] = {&host_pref_type, &last_loc_type, &read_mostly};
        size_t sizes[3] = {sizeof(int), sizeof(int), sizeof(int)};
        mc_mem_range_attr_t attrs[3] = {MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_TYPE,
                                        MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE,
                                        MC_MEM_RANGE_ATTR_READ_MOSTLY};

        PARITY_SECTION("cuMemRangeGetAttributes/three") {
            rc = mc_mem_range_get_attributes(ctx, data, sizes, attrs, 3, managed[0], MIB(2));
        }

        PARITY_CHECK(rc == MC_OK);
    }

    printf("range attributes -> pref type %d, last prefetch type %d, read mostly %d\n",
           host_pref_type, last_loc_type, read_mostly);

    PARITY_SECTION("cuMemPrefetchAsync/gpu") {
        rc = mc_mem_prefetch(ctx, managed[0], MIB(2), device0, stream);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    PARITY_SECTION("cuMemPrefetchAsync/host") {
        rc = mc_mem_prefetch(ctx, managed[0], MIB(2), host0, stream);
    }

    PARITY_CHECK(rc == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    PARITY_SECTION("cuMemRangeGetAttribute/last-prefetch") {
        rc = mc_mem_range_get_attribute(ctx, &last_loc_type, sizeof(last_loc_type),
                                        MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE, managed[0],
                                        MIB(2));
    }

    PARITY_CHECK(rc == MC_OK);
    printf("last prefetch location type -> %d\n", last_loc_type);

    batch_ptr[0] = managed[0];
    batch_size[0] = MIB(2);
    PARITY_SECTION("cuMemPrefetchBatchAsync/one") {
        rc = mc_mem_prefetch_batch(ctx, (const void *const *)batch_ptr, batch_size, 1, &device0,
                                   loc_starts, 1, 0, stream);
    }

    printf("cuMemPrefetchBatchAsync -> %d\n", (int)rc);
    PARITY_SECTION("cuMemDiscardBatchAsync/one") {
        rc = mc_mem_discard_batch(ctx, (const void *const *)batch_ptr, batch_size, 1, 0, stream);
    }

    printf("cuMemDiscardBatchAsync -> %d\n", (int)rc);
    PARITY_SECTION("cuMemDiscardAndPrefetchBatchAsync/one") {
        rc = mc_mem_discard_and_prefetch_batch(ctx, (const void *const *)batch_ptr, batch_size, 1,
                                               &device0, loc_starts, 1, 0, stream);
    }

    printf("cuMemDiscardAndPrefetchBatchAsync -> %d\n", (int)rc);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);

    /* No libmc call: see the header. */
    PARITY_SECTION("cuMemBatchDecompressAsync/empty") {}

    PARITY_SECTION("cuMemFree/managed/2MiB") {
        PARITY_CHECK(mc_free(ctx, managed[0]) == MC_OK);
    }

    PARITY_SECTION("cuMemFree/managed/2MiB/second") {
        PARITY_CHECK(mc_free(ctx, managed[1]) == MC_OK);
    }

    PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
