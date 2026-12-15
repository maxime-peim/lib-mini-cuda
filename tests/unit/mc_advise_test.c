/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_advise_test — managed-memory advice makes the UVM calls libcuda made on
 * an A2 (probes/memory/mem_advise), and the range queries read it back per
 * page as libcuda answered them.  No GPU: the allocation table is filled
 * directly and the UVM wrappers are fakes that record the last call.
 */

#include "context/context.h"
#include "gpu/process.h"
#include "memory/alloc.h"
#include "memory/block.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <nvCpuUuid.h>
#include <nvstatus.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define MANAGED 0x732660000000ULL
#define PIECE MANAGED               /* 1000 bytes */
#define NEIGHBOUR (MANAGED + 0x400) /* 1000 bytes, the same page */
#define DEVICE 0x10008000000ULL

/* The last UVM call: which, over what, for whom. */
static struct {
    int calls;
    char what[24];
    NvU64 base;
    NvU64 length;
    NvU8 uuid[NV_UUID_LEN];
    NvS32 node;
} last;

static NV_STATUS called(const char *what, NvU64 base, NvU64 length, const NvU8 *uuid, NvS32 node) {
    last.calls++;
    snprintf(last.what, sizeof(last.what), "%s", what);
    last.base = base;
    last.length = length;
    memset(last.uuid, 0, NV_UUID_LEN);
    if (uuid != nullptr) {
        memcpy(last.uuid, uuid, NV_UUID_LEN);
    }

    last.node = node;
    return base < MANAGED ? NV_ERR_INVALID_ADDRESS : NV_OK;
}

NV_STATUS __wrap_mc__uvm_enable_read_duplication(int fd, NvU64 base, NvU64 length);
NV_STATUS __wrap_mc__uvm_disable_read_duplication(int fd, NvU64 base, NvU64 length);
NV_STATUS __wrap_mc__uvm_set_preferred_location(int fd, NvU64 base, NvU64 length,
                                                const NvU8 uuid[NV_UUID_LEN], NvS32 node);
NV_STATUS __wrap_mc__uvm_unset_preferred_location(int fd, NvU64 base, NvU64 length);
NV_STATUS __wrap_mc__uvm_set_accessed_by(int fd, NvU64 base, NvU64 length,
                                         const NvU8 uuid[NV_UUID_LEN]);
NV_STATUS __wrap_mc__uvm_unset_accessed_by(int fd, NvU64 base, NvU64 length,
                                           const NvU8 uuid[NV_UUID_LEN]);

NV_STATUS __wrap_mc__uvm_enable_read_duplication(int fd, NvU64 base, NvU64 length) {
    (void)fd;
    return called("enable-dup", base, length, nullptr, 0);
}

NV_STATUS __wrap_mc__uvm_disable_read_duplication(int fd, NvU64 base, NvU64 length) {
    (void)fd;
    return called("disable-dup", base, length, nullptr, 0);
}

NV_STATUS __wrap_mc__uvm_set_preferred_location(int fd, NvU64 base, NvU64 length,
                                                const NvU8 uuid[NV_UUID_LEN], NvS32 node) {
    (void)fd;
    return called("set-preferred", base, length, uuid, node);
}

NV_STATUS __wrap_mc__uvm_unset_preferred_location(int fd, NvU64 base, NvU64 length) {
    (void)fd;
    return called("unset-preferred", base, length, nullptr, 0);
}

NV_STATUS __wrap_mc__uvm_set_accessed_by(int fd, NvU64 base, NvU64 length,
                                         const NvU8 uuid[NV_UUID_LEN]) {
    (void)fd;
    return called("set-accessed", base, length, uuid, 0);
}

NV_STATUS __wrap_mc__uvm_unset_accessed_by(int fd, NvU64 base, NvU64 length,
                                           const NvU8 uuid[NV_UUID_LEN]) {
    (void)fd;
    return called("unset-accessed", base, length, uuid, 0);
}

static const mc_mem_location_t gpu = {MC_MEM_LOCATION_TYPE_DEVICE, 0};
static const mc_mem_location_t host = {MC_MEM_LOCATION_TYPE_HOST, 0};
static const mc_mem_location_t numa = {MC_MEM_LOCATION_TYPE_HOST_NUMA, 0};
static const mc_mem_location_t device7 = {MC_MEM_LOCATION_TYPE_DEVICE, 7};
static const mc_mem_location_t none = {MC_MEM_LOCATION_TYPE_INVALID, 0};

static mc_ctx_t *make_ctx(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    mc_alloc_t *s;

    memset(ctx->gpu_inst_uuid, 0x76, NV_UUID_LEN);
    ctx->blocks = calloc(2, sizeof(*ctx->blocks));
    ctx->blocks[0] = (mc_block_t){.va = MANAGED,
                                  .size = 2u << 20,
                                  .kind = MC_BLOCK_MANAGED,
                                  .hints = calloc((2u << 20) / 4096, sizeof(mc_page_hint_t))};
    ctx->blocks[1] = (mc_block_t){.va = DEVICE, .size = 2u << 20};
    ctx->block_len = ctx->block_cap = 2;

    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)PIECE,
                      .gpu_va = PIECE,
                      .size = 1000,
                      .requested = 1000,
                      .kind = MC_ALLOC_MANAGED,
                      .block = 0};
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)NEIGHBOUR,
                      .gpu_va = NEIGHBOUR,
                      .size = 1000,
                      .requested = 1000,
                      .kind = MC_ALLOC_MANAGED,
                      .block = 0};
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)DEVICE,
                      .gpu_va = DEVICE,
                      .size = 1000,
                      .requested = 1000,
                      .kind = MC_ALLOC_DEVICE_BLOCK,
                      .block = 1};
    return ctx;
}

static mc_status_t advise(mc_ctx_t *ctx, uint64_t p, size_t n, mc_mem_advise_t a,
                          mc_mem_location_t loc) {
    return mc_mem_advise(ctx, (void *)p, n, a, loc);
}

/* One int attribute of [p, p + n), poisoned first. */
static int query(mc_ctx_t *ctx, uint64_t p, size_t n, mc_mem_range_attr_t attr) {
    int v = 0x5a5a5a5a;

    EXPECT(mc_mem_range_get_attribute(ctx, &v, sizeof(v), attr, (void *)p, n) == MC_OK);
    return v;
}

static bool is_uuid(const NvU8 *uuid) {
    return memcmp(last.uuid, uuid, NV_UUID_LEN) == 0;
}

static void test_calls(mc_ctx_t *ctx) {
    const NvU8 *cpu = NV_PROCESSOR_UUID_CPU_DEFAULT.uuid;

    /* A piece's advice covers the page it touches. */
    last.calls = 0;
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_PREFERRED_LOCATION, gpu) == MC_OK);
    EXPECT(last.calls == 1 && strcmp(last.what, "set-preferred") == 0);
    EXPECT(last.base == MANAGED && last.length == 0x1000);
    EXPECT(is_uuid(ctx->gpu_inst_uuid) && last.node == 0);
    EXPECT(advise(ctx, PIECE + 100, 10, MC_MEM_ADVISE_SET_PREFERRED_LOCATION, host) == MC_OK);
    EXPECT(is_uuid(cpu) && last.node == -1 && last.length == 0x1000);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_ACCESSED_BY, host) == MC_OK);
    EXPECT(strcmp(last.what, "set-accessed") == 0 && is_uuid(cpu));

    /* A repeat calls again. */
    last.calls = 0;
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_READ_MOSTLY, gpu) == MC_OK);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_READ_MOSTLY, gpu) == MC_OK);
    EXPECT(last.calls == 2 && strcmp(last.what, "enable-dup") == 0);

    /* Locations: read-mostly ignores the device, a NUMA node does nothing or
     * is refused, another device is refused but for unset-preferred. */
    last.calls = 0;
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_UNSET_READ_MOSTLY, device7) == MC_OK);
    EXPECT(last.calls == 1 && strcmp(last.what, "disable-dup") == 0);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_READ_MOSTLY, numa) == MC_OK);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_PREFERRED_LOCATION, numa) == MC_OK);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_ACCESSED_BY, numa) == MC_EINVAL);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_PREFERRED_LOCATION, device7) == MC_EINVAL);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_UNSET_ACCESSED_BY, device7) == MC_EINVAL);
    EXPECT(last.calls == 1);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_UNSET_PREFERRED_LOCATION, device7) == MC_OK);
    EXPECT(last.calls == 2 && strcmp(last.what, "unset-preferred") == 0);

    /* Refusals with no call; an unknown pointer goes to UVM. */
    last.calls = 0;
    EXPECT(advise(ctx, PIECE, 0, MC_MEM_ADVISE_SET_READ_MOSTLY, gpu) == MC_EINVAL);
    EXPECT(advise(ctx, PIECE, 1001, MC_MEM_ADVISE_SET_READ_MOSTLY, gpu) == MC_EINVAL);
    EXPECT(advise(ctx, DEVICE, 1000, MC_MEM_ADVISE_SET_READ_MOSTLY, gpu) == MC_EINVAL);
    EXPECT(advise(ctx, PIECE, 1000, (mc_mem_advise_t)99, gpu) == MC_EINVAL);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_READ_MOSTLY, none) == MC_EINVAL);
    EXPECT(last.calls == 0);
    EXPECT(advise(ctx, 0x1000, 4096, MC_MEM_ADVISE_SET_PREFERRED_LOCATION, gpu) == MC_EINVAL);
    EXPECT(last.calls == 1 && last.base == 0x1000);
}

static void test_queries(mc_ctx_t *ctx) {
    int by[4];
    int64_t wide = 0;
    size_t size = sizeof(by);
    mc_mem_range_attr_t attr = MC_MEM_RANGE_ATTR_ACCESSED_BY;
    void *data = by;

    /* Fresh: no advice at all. */
    EXPECT(query(ctx, PIECE, 1000, MC_MEM_RANGE_ATTR_READ_MOSTLY) == 0);
    EXPECT(query(ctx, PIECE, 1000, MC_MEM_RANGE_ATTR_PREFERRED_LOCATION) == -2);

    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_READ_MOSTLY, gpu) == MC_OK);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_PREFERRED_LOCATION, gpu) == MC_OK);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_ACCESSED_BY, gpu) == MC_OK);
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_ACCESSED_BY, host) == MC_OK);

    /* The neighbour shares the page, so it reads as advised. */
    EXPECT(query(ctx, NEIGHBOUR, 1000, MC_MEM_RANGE_ATTR_READ_MOSTLY) == 1);
    EXPECT(query(ctx, NEIGHBOUR, 1000, MC_MEM_RANGE_ATTR_PREFERRED_LOCATION) == 0);
    EXPECT(query(ctx, NEIGHBOUR, 1000, MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_TYPE) == 1);
    EXPECT(query(ctx, NEIGHBOUR, 1000, MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_ID) == 0);
    EXPECT(query(ctx, NEIGHBOUR, 1000, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION) == -2);
    EXPECT(query(ctx, NEIGHBOUR, 1000, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE) == 0);

    /* Accessed-by: the device, then the host, then -2; as many as fit. */
    memset(by, 0x5a, sizeof(by));
    EXPECT(mc_mem_range_get_attribute(ctx, by, sizeof(by), MC_MEM_RANGE_ATTR_ACCESSED_BY,
                                      (void *)PIECE, 1000) == MC_OK);
    EXPECT(by[0] == 0 && by[1] == -1 && by[2] == -2 && by[3] == -2);
    memset(by, 0x5a, sizeof(by));
    EXPECT(mc_mem_range_get_attribute(ctx, by, 4, MC_MEM_RANGE_ATTR_ACCESSED_BY, (void *)PIECE,
                                      1000) == MC_OK);
    EXPECT(by[0] == 0 && by[1] == 0x5a5a5a5a);

    /* The host preferred location reads -1 and type HOST. */
    EXPECT(advise(ctx, PIECE, 1000, MC_MEM_ADVISE_SET_PREFERRED_LOCATION, host) == MC_OK);
    EXPECT(query(ctx, PIECE, 1000, MC_MEM_RANGE_ATTR_PREFERRED_LOCATION) == -1);
    EXPECT(query(ctx, PIECE, 1000, MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_TYPE) == 2);

    /* Sizes, attributes, length. */
    EXPECT(mc_mem_range_get_attribute(ctx, &wide, 8, MC_MEM_RANGE_ATTR_READ_MOSTLY, (void *)PIECE,
                                      1000) == MC_EINVAL);
    EXPECT(mc_mem_range_get_attribute(ctx, by, 6, MC_MEM_RANGE_ATTR_ACCESSED_BY, (void *)PIECE,
                                      1000) == MC_EINVAL);
    EXPECT(mc_mem_range_get_attribute(ctx, by, 4, (mc_mem_range_attr_t)99, (void *)PIECE, 1000) ==
           MC_EINVAL);
    EXPECT(mc_mem_range_get_attribute(ctx, by, 4, MC_MEM_RANGE_ATTR_READ_MOSTLY, (void *)PIECE,
                                      0) == MC_EINVAL);

    /* Ranges: across two allocations, device memory, unknown memory. */
    EXPECT(mc_mem_range_get_attribute(ctx, by, 4, MC_MEM_RANGE_ATTR_READ_MOSTLY, (void *)PIECE,
                                      NEIGHBOUR + 1000 - PIECE) == MC_EINVAL);
    EXPECT(mc_mem_range_get_attribute(ctx, by, 4, MC_MEM_RANGE_ATTR_READ_MOSTLY, (void *)DEVICE,
                                      1000) == MC_EINVAL);
    EXPECT(query(ctx, 0x1000, 4096, MC_MEM_RANGE_ATTR_PREFERRED_LOCATION) == -2);
    EXPECT(query(ctx, 0x1000, 4096, MC_MEM_RANGE_ATTR_READ_MOSTLY) == 0);

    /* The batch is the single query, attribute by attribute. */
    memset(by, 0x5a, sizeof(by));
    EXPECT(mc_mem_range_get_attributes(ctx, &data, &size, &attr, 1, (void *)PIECE, 1000) == MC_OK);
    EXPECT(by[0] == 0 && by[1] == -1);
}

int main(void) {
    mc_ctx_t *ctx = make_ctx();

    mc__process_ready(); /* the contexts below are built by hand */

    test_calls(ctx);
    memset(ctx->blocks[0].hints, 0, (2u << 20) / 4096 * sizeof(mc_page_hint_t));
    test_queries(ctx);

    free(ctx->blocks[0].hints);
    free(ctx->allocs);
    free(ctx->blocks);
    free(ctx);

    if (failures != 0) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    puts("mc_advise_test: ok");
    return 0;
}
