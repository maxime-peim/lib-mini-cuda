/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_pointer_test — pointer attributes answer as libcuda's did on an A2
 * (probes/memory/mem_pointer): for a device piece inside a P2P-registered
 * block, a pinned piece inside a host block and a registration inside a page,
 * for an unknown pointer, singly and in a batch; and from another context, or
 * none, through the pointer index.  No GPU: the allocation
 * table is filled directly.
 */

#include "context/context.h"
#include "gpu/process.h"
#include "memory/alloc.h"
#include "memory/block.h"
#include "memory/ptr_index.h"

#include <mc/mc.h>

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

#define BLOCK 0x10008000000ULL
#define PIECE (BLOCK + 0x400)
#define HOST_BLOCK 0x10007e00000ULL
#define HOST (HOST_BLOCK + 0x10000)
#define PAGE 0x59f907b58000ULL
#define MANAGED 0x732660000000ULL
#define WC_BLOCK 0x1000c000000ULL
#define POOLED 0xa76000000ULL

static mc_ctx_t *make_ctx(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    mc_alloc_t *s;

    ctx->device_index = 1;
    ctx->p2p_va_space_token = 0xfe00;
    ctx->blocks = calloc(4, sizeof(*ctx->blocks));
    ctx->blocks[0] = (mc_block_t){.va = BLOCK, .size = 2u << 20, .registered = true, .id = 0x2b};
    ctx->blocks[1] =
        (mc_block_t){.va = HOST_BLOCK, .size = 2u << 20, .kind = MC_BLOCK_HOST, .id = 0x2c};
    ctx->blocks[2] =
        (mc_block_t){.va = MANAGED, .size = 2u << 20, .kind = MC_BLOCK_MANAGED, .id = 0x2d};
    ctx->blocks[3] = (mc_block_t){.va = WC_BLOCK, .size = 2u << 20, .kind = MC_BLOCK_HOST_WC};
    ctx->block_len = ctx->block_cap = 4;

    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)PIECE,
                      .gpu_va = PIECE,
                      .size = 1000,
                      .requested = 1000,
                      .kind = MC_ALLOC_DEVICE_BLOCK,
                      .block = 0,
                      .buffer_id = 0x315};
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)HOST,
                      .gpu_va = HOST,
                      .size = 1000,
                      .requested = 1000,
                      .kind = MC_ALLOC_HOST_BLOCK,
                      .block = 1};
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)(PAGE + 100),
                      .gpu_va = PAGE + 100,
                      .size = 1000,
                      .requested = 1000,
                      .kind = MC_ALLOC_HOST_REGISTERED,
                      .map_base = PAGE,
                      .map_size = 4096,
                      .block_id = 0x2e};
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)MANAGED,
                      .gpu_va = MANAGED,
                      .size = 2u << 20,
                      .requested = 2u << 20,
                      .kind = MC_ALLOC_MANAGED,
                      .block = 2};
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)WC_BLOCK,
                      .gpu_va = WC_BLOCK,
                      .size = 4096,
                      .requested = 4096,
                      .kind = MC_ALLOC_HOST_BLOCK,
                      .block = 3};
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)POOLED,
                      .gpu_va = POOLED,
                      .size = 4096,
                      .requested = 4096,
                      .kind = MC_ALLOC_MEMPOOL};
    return ctx;
}

static uint64_t get64(mc_ctx_t *ctx, uint64_t p, mc_pointer_attr_t a, mc_status_t want) {
    uint64_t v = 0xa5a5a5a5a5a5a5a5ULL;
    EXPECT(mc_pointer_get_attribute(ctx, (void *)p, a, &v) == want);
    return v;
}

static void test_device_piece(mc_ctx_t *ctx) {
    uint64_t p = PIECE + 100;
    mc_pointer_p2p_tokens_t t;

    EXPECT(get64(ctx, p, MC_POINTER_ATTR_MEMORY_TYPE, MC_OK) == 0xa5a5a5a500000002ULL);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_DEVICE_POINTER, MC_OK) == PIECE + 100);
    /* Device memory has no host pointer: refused, with zero written. */
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_HOST_POINTER, MC_EINVAL) == 0);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_DEVICE_ORDINAL, MC_OK) == 0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_RANGE_START, MC_OK) == PIECE);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_RANGE_SIZE, MC_OK) == 1000);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_MAPPED, MC_OK) == 0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_GPUDIRECT_RDMA_CAPABLE, MC_OK) == 0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_ACCESS_FLAGS, MC_OK) == 0xa5a5a5a500000003ULL);
    /* The mapping is the block, not the piece. */
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_MAPPING_BASE, MC_OK) == BLOCK);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_MAPPING_SIZE, MC_OK) == 2u << 20);

    memset(&t, 0xa5, sizeof(t));
    /* Tokens given set SYNC_MEMOPS (memory/mem_claims_pointer, p2p-tokens/device). */
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000000ULL);
    EXPECT(mc_pointer_get_attribute(ctx, (void *)p, MC_POINTER_ATTR_P2P_TOKENS, &t) == MC_OK);
    EXPECT(t.p2p_token == 0 && t.va_space_token == 0xfe00);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000001ULL);
    EXPECT(((const unsigned char *)&t)[sizeof(t) - 1] == 0xa5);

    /* Past the requested size, still inside the piece's units: unknown. */
    EXPECT(get64(ctx, PIECE + 1000, MC_POINTER_ATTR_MEMORY_TYPE, MC_EINVAL) ==
           0xa5a5a5a5a5a5a5a5ULL);
    /* An attribute CUDA does not number. */
    EXPECT(get64(ctx, p, (mc_pointer_attr_t)99, MC_EUNSUPPORTED) == 0xa5a5a5a5a5a5a5a5ULL);
}

static void test_host(mc_ctx_t *ctx) {
    mc_pointer_p2p_tokens_t t;

    memset(&t, 0xa5, sizeof(t));
    EXPECT(get64(ctx, HOST + 100, MC_POINTER_ATTR_MEMORY_TYPE, MC_OK) == 0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, HOST + 100, MC_POINTER_ATTR_HOST_POINTER, MC_OK) == HOST + 100);
    EXPECT(get64(ctx, HOST + 100, MC_POINTER_ATTR_DEVICE_POINTER, MC_OK) == HOST + 100);
    EXPECT(get64(ctx, HOST + 100, MC_POINTER_ATTR_RANGE_SIZE, MC_OK) == 1000);
    EXPECT(get64(ctx, HOST + 100, MC_POINTER_ATTR_GPUDIRECT_RDMA_CAPABLE, MC_OK) ==
           0xa5a5a5a500000000ULL);
    /* The mapping is the host block. */
    EXPECT(get64(ctx, HOST + 100, MC_POINTER_ATTR_MAPPING_BASE, MC_OK) == HOST_BLOCK);
    EXPECT(get64(ctx, HOST + 100, MC_POINTER_ATTR_MAPPING_SIZE, MC_OK) == 2u << 20);
    /* Host memory has no P2P tokens: refused, with zeros written. */
    EXPECT(mc_pointer_get_attribute(ctx, (void *)(HOST + 100), MC_POINTER_ATTR_P2P_TOKENS, &t) ==
           MC_EINVAL);
    EXPECT(t.p2p_token == 0 && t.va_space_token == 0);
    /* Past 1000 bytes is outside, though the block holds it. */
    EXPECT(get64(ctx, HOST + 1000, MC_POINTER_ATTR_MEMORY_TYPE, MC_EINVAL) ==
           0xa5a5a5a5a5a5a5a5ULL);

    /* A registration's mapping is its pages. */
    EXPECT(get64(ctx, PAGE + 200, MC_POINTER_ATTR_RANGE_START, MC_OK) == PAGE + 100);
    EXPECT(get64(ctx, PAGE + 200, MC_POINTER_ATTR_MAPPING_BASE, MC_OK) == PAGE);
    EXPECT(get64(ctx, PAGE + 200, MC_POINTER_ATTR_MAPPING_SIZE, MC_OK) == 4096);
    EXPECT(get64(ctx, PAGE + 99, MC_POINTER_ATTR_MEMORY_TYPE, MC_EINVAL) == 0xa5a5a5a5a5a5a5a5ULL);
}

/* Managed memory: device memory with a host pointer, P2P tokens but no RDMA,
 * its block as the mapping. */
static void test_managed(mc_ctx_t *ctx) {
    uint64_t p = MANAGED + 100;
    mc_pointer_p2p_tokens_t t;

    EXPECT(get64(ctx, p, MC_POINTER_ATTR_MEMORY_TYPE, MC_OK) == 0xa5a5a5a500000002ULL);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_HOST_POINTER, MC_OK) == p);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_DEVICE_POINTER, MC_OK) == p);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_IS_MANAGED, MC_OK) == 0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_GPUDIRECT_RDMA_CAPABLE, MC_OK) == 0xa5a5a5a500000000ULL);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_MAPPING_BASE, MC_OK) == MANAGED);
    EXPECT(get64(ctx, p, MC_POINTER_ATTR_MAPPING_SIZE, MC_OK) == 2u << 20);
    EXPECT(mc_pointer_get_attribute(ctx, (void *)p, MC_POINTER_ATTR_P2P_TOKENS, &t) == MC_OK);
    EXPECT(t.va_space_token == 0xfe00);
    EXPECT(get64(ctx, PIECE + 100, MC_POINTER_ATTR_IS_MANAGED, MC_OK) == 0xa5a5a5a500000000ULL);
}

static void test_batch(mc_ctx_t *ctx) {
    mc_pointer_attr_t attrs[] = {
        MC_POINTER_ATTR_MEMORY_TYPE,  MC_POINTER_ATTR_DEVICE_POINTER,
        MC_POINTER_ATTR_HOST_POINTER, MC_POINTER_ATTR_DEVICE_ORDINAL,
        MC_POINTER_ATTR_RANGE_START,  MC_POINTER_ATTR_MAPPED,
        MC_POINTER_ATTR_ACCESS_FLAGS, MC_POINTER_ATTR_MAPPING_SIZE,
    };

    enum {
        N = sizeof(attrs) / sizeof(attrs[0])
    };

    uint64_t v[N];
    void *data[N];

    for (int i = 0; i < N; i++) {
        data[i] = &v[i];
    }

    /* Unknown pointer: success, with libcuda's defaults; the range untouched. */
    memset(v, 0xa5, sizeof(v));
    EXPECT(mc_pointer_get_attributes(ctx, (void *)0x1000, N, attrs, data) == MC_OK);
    EXPECT(v[0] == 0xa5a5a5a500000000ULL);
    EXPECT(v[1] == 0x1000 && v[2] == 0x1000);
    EXPECT(v[3] == 0xa5a5a5a5ffffffffULL);
    EXPECT(v[4] == 0xa5a5a5a5a5a5a5a5ULL);
    EXPECT(v[5] == 0xa5a5a5a500000000ULL);
    EXPECT(v[6] == 0xa5a5a5a500000003ULL);
    EXPECT(v[7] == 0);

    /* An unknown pointer is not managed. */
    mc_pointer_attr_t managed_attr[] = {MC_POINTER_ATTR_IS_MANAGED};
    memset(v, 0xa5, sizeof(v));
    EXPECT(mc_pointer_get_attributes(ctx, (void *)0x1000, 1, managed_attr, data) == MC_OK);
    EXPECT(v[0] == 0xa5a5a5a500000000ULL);

    /* Device memory: the host pointer reads as 0 instead of failing. */
    memset(v, 0xa5, sizeof(v));
    EXPECT(mc_pointer_get_attributes(ctx, (void *)PIECE, N, attrs, data) == MC_OK);
    EXPECT(v[0] == 0xa5a5a5a500000002ULL && v[1] == PIECE && v[2] == 0);

    /* P2P tokens fail a batch, after what comes before is written. */
    mc_pointer_attr_t two[] = {MC_POINTER_ATTR_MEMORY_TYPE, MC_POINTER_ATTR_P2P_TOKENS};
    memset(v, 0xa5, sizeof(v));
    EXPECT(mc_pointer_get_attributes(ctx, (void *)PIECE, 2, two, data) == MC_EINVAL);
    EXPECT(v[0] == 0xa5a5a5a500000002ULL && v[1] == 0xa5a5a5a5a5a5a5a5ULL);
}

/* SYNC_MEMOPS, as libcuda's read and set (probes/memory/mem_edges). */
/* The context, ids, IPC, decompression and pool attributes, as libcuda gave
 * them for each kind (mem_pointer, and pool pointers on 2026-12-09). */
static void test_ids(mc_ctx_t *ctx) {
    EXPECT(get64(ctx, PIECE + 100, MC_POINTER_ATTR_CONTEXT, MC_OK) == (uint64_t)(uintptr_t)ctx);
    EXPECT(get64(ctx, PIECE + 100, MC_POINTER_ATTR_BUFFER_ID, MC_OK) == 0x315);
    EXPECT(get64(ctx, PIECE + 100, MC_POINTER_ATTR_MEMORY_BLOCK_ID, MC_OK) == 0x2b);
    EXPECT(get64(ctx, PIECE, MC_POINTER_ATTR_IS_LEGACY_IPC_CAPABLE, MC_OK) ==
           0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, PIECE, MC_POINTER_ATTR_HW_DECOMPRESS_CAPABLE, MC_OK) ==
           0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, PIECE, MC_POINTER_ATTR_ALLOWED_HANDLE_TYPES, MC_OK) == 0);
    EXPECT(get64(ctx, PIECE, MC_POINTER_ATTR_MEMPOOL_HANDLE, MC_OK) == 0);

    EXPECT(get64(ctx, HOST, MC_POINTER_ATTR_CONTEXT, MC_OK) == (uint64_t)(uintptr_t)ctx);
    EXPECT(get64(ctx, HOST, MC_POINTER_ATTR_MEMORY_BLOCK_ID, MC_OK) == 0x2c);
    EXPECT(get64(ctx, HOST, MC_POINTER_ATTR_IS_LEGACY_IPC_CAPABLE, MC_OK) == 0xa5a5a5a500000000ULL);
    EXPECT(get64(ctx, MANAGED, MC_POINTER_ATTR_MEMORY_BLOCK_ID, MC_OK) == 0x2d);
    EXPECT(get64(ctx, MANAGED, MC_POINTER_ATTR_HW_DECOMPRESS_CAPABLE, MC_OK) ==
           0xa5a5a5a500000000ULL);
    EXPECT(get64(ctx, PAGE + 100, MC_POINTER_ATTR_MEMORY_BLOCK_ID, MC_OK) == 0x2e);

    EXPECT(get64(ctx, POOLED, MC_POINTER_ATTR_CONTEXT, MC_OK) == 0);
    EXPECT(get64(ctx, POOLED, MC_POINTER_ATTR_IS_LEGACY_IPC_CAPABLE, MC_OK) ==
           0xa5a5a5a500000000ULL);
}

static void test_sync_memops(mc_ctx_t *ctx) {
    mc_pointer_attr_t sync[] = {MC_POINTER_ATTR_SYNC_MEMOPS};
    uint32_t v = 2;
    uint64_t got;
    void *data[] = {&got};

    /* Set by test_managed's P2P tokens query; host memory refused its tokens. */
    EXPECT(get64(ctx, PIECE + 100, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, MANAGED, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000001ULL);
    EXPECT(get64(ctx, HOST, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000000ULL);
    EXPECT(get64(ctx, PAGE + 100, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000000ULL);
    EXPECT(get64(ctx, POOLED, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000000ULL);

    /* Any nonzero value reads 1, set through an interior pointer. */
    EXPECT(mc_pointer_set_attribute(ctx, (void *)(HOST + 100), MC_POINTER_ATTR_SYNC_MEMOPS, &v) ==
           MC_OK);
    EXPECT(get64(ctx, HOST, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000001ULL);
    v = 0;
    EXPECT(mc_pointer_set_attribute(ctx, (void *)PIECE, MC_POINTER_ATTR_SYNC_MEMOPS, &v) == MC_OK);
    EXPECT(get64(ctx, PIECE, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000000ULL);

    EXPECT(mc_pointer_set_attribute(ctx, (void *)0x1000, MC_POINTER_ATTR_SYNC_MEMOPS, &v) ==
           MC_EINVAL);
    EXPECT(mc_pointer_set_attribute(ctx, (void *)PIECE, MC_POINTER_ATTR_MEMORY_TYPE, &v) ==
           MC_EINVAL);
    EXPECT(mc_pointer_set_attribute(ctx, (void *)PIECE, MC_POINTER_ATTR_ACCESS_FLAGS, &v) ==
           MC_EINVAL);

    got = 0xa5a5a5a5a5a5a5a5ULL;
    EXPECT(mc_pointer_get_attributes(ctx, (void *)0x1000, 1, sync, data) == MC_OK);
    EXPECT(got == 0xa5a5a5a500000000ULL);
}

/* cuMemHostGetFlags's answers (probes/memory/mem_edges). */
static void test_host_flags(mc_ctx_t *ctx) {
    unsigned f = 0xa5;

    EXPECT(mc_host_get_flags(ctx, (void *)(HOST + 100), &f) == MC_OK && f == MC_HOST_DEVICEMAP);
    EXPECT(mc_host_get_flags(ctx, (void *)WC_BLOCK, &f) == MC_OK &&
           f == (MC_HOST_DEVICEMAP | MC_HOST_WRITECOMBINED));
    EXPECT(mc_host_get_flags(ctx, (void *)(PAGE + 200), &f) == MC_OK && f == MC_HOST_DEVICEMAP);
    EXPECT(mc_host_get_flags(ctx, (void *)MANAGED, &f) == MC_OK && f == MC_HOST_DEVICEMAP);
    f = 0xa5;
    EXPECT(mc_host_get_flags(ctx, (void *)PIECE, &f) == MC_EINVAL && f == 0xa5);
    EXPECT(mc_host_get_flags(ctx, (void *)POOLED, &f) == MC_EINVAL);
    EXPECT(mc_host_get_flags(ctx, (void *)0x1000, &f) == MC_EINVAL && f == 0xa5);
}

/* cuMemAllocPitch's rule (probes/memory/mem_info, mem_edges).  A height that
 * takes the size past the device's memory is RM's refusal, MC_EALLOC, after the
 * pitch is worked out, as libcuda's OUT_OF_MEMORY (memory/mem_claims_alloc). */
static void test_pitch(mc_ctx_t *ctx) {
    const size_t tall = (size_t)1 << 24;
    size_t pitch = 0;
    void *ptr = nullptr;

    EXPECT(mc_malloc_pitch(ctx, 4097, tall, 4, &pitch, &ptr) == MC_EALLOC && ptr == nullptr &&
           pitch == 4608);
    EXPECT(mc_malloc_pitch(ctx, 1, tall, 16, &pitch, &ptr) == MC_EALLOC && ptr == nullptr &&
           pitch == 512);
    EXPECT(mc_malloc_pitch(ctx, 512, tall, 8, &pitch, &ptr) == MC_EALLOC && ptr == nullptr &&
           pitch == 512);
    EXPECT(mc_malloc_pitch(ctx, 513, tall, 4, &pitch, &ptr) == MC_EALLOC && ptr == nullptr &&
           pitch == 1024);
    pitch = 7;
    EXPECT(mc_malloc_pitch(ctx, 100, 10, 2, &pitch, &ptr) == MC_EINVAL && ptr == nullptr &&
           pitch == 7);
    EXPECT(mc_malloc_pitch(ctx, 100, 10, 32, &pitch, &ptr) == MC_EINVAL && ptr == nullptr &&
           pitch == 7);
    EXPECT(mc_malloc_pitch(ctx, 0, 10, 4, &pitch, &ptr) == MC_EINVAL && ptr == nullptr &&
           pitch == 7);
    EXPECT(mc_malloc_pitch(ctx, 100, 0, 4, &pitch, &ptr) == MC_EINVAL && ptr == nullptr &&
           pitch == 7);
    EXPECT(mc_malloc_pitch(ctx, SIZE_MAX, 1, 4, &pitch, &ptr) == MC_EINVAL && ptr == nullptr &&
           pitch == 7);
    EXPECT(mc_malloc_pitch(ctx, 1u << 20, SIZE_MAX, 4, &pitch, &ptr) == MC_EINVAL &&
           ptr == nullptr && pitch == 7);
}

/* Another context's pointer, and none (probes/memory/mem_pointer_xctx): the
 * owner's facts are answered from the process's index, DEVICE_POINTER alone
 * needs a context, and a change the owner makes is seen. */
static void test_xctx(mc_ctx_t *ctx) {
    mc_ctx_t other = {};
    mc_ctx_t *owner = nullptr;
    uint32_t v = 1;

    mc__ptr_index_add(ctx, &ctx->allocs[0]);
    EXPECT(mc_pointer_get_attribute(&other, (void *)(PIECE + 100), (mc_pointer_attr_t)1, &owner) ==
               MC_OK &&
           owner == ctx);
    owner = nullptr;
    EXPECT(mc_pointer_get_attribute(nullptr, (void *)(PIECE + 100), (mc_pointer_attr_t)1, &owner) ==
               MC_OK &&
           owner == ctx);
    EXPECT(get64(nullptr, PIECE + 100, MC_POINTER_ATTR_DEVICE_ORDINAL, MC_OK) ==
           0xa5a5a5a500000001ULL);
    EXPECT(get64(nullptr, PIECE + 100, MC_POINTER_ATTR_MAPPING_BASE, MC_OK) == BLOCK);
    EXPECT(get64(&other, PIECE + 100, MC_POINTER_ATTR_DEVICE_POINTER, MC_OK) == PIECE + 100);
    EXPECT(get64(nullptr, PIECE + 100, MC_POINTER_ATTR_DEVICE_POINTER, MC_ECONTEXT) ==
           0xa5a5a5a5a5a5a5a5ULL);
    /* The batch answers it with no context (memory/mem_claims_pointer, no-ctx/device). */
    {
        mc_pointer_attr_t dp[] = {MC_POINTER_ATTR_DEVICE_POINTER};
        uint64_t got = 0;
        void *data[] = {&got};

        EXPECT(mc_pointer_get_attributes(nullptr, (void *)(PIECE + 100), 1, dp, data) == MC_OK &&
               got == PIECE + 100);
    }

    EXPECT(get64(nullptr, PIECE, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000000ULL);
    EXPECT(mc_pointer_set_attribute(ctx, (void *)PIECE, MC_POINTER_ATTR_SYNC_MEMOPS, &v) == MC_OK);
    EXPECT(get64(nullptr, PIECE, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000001ULL);
    /* Another context does not write the owner's table. */
    EXPECT(mc_pointer_set_attribute(&other, (void *)PIECE, MC_POINTER_ATTR_SYNC_MEMOPS, &v) ==
           MC_EINVAL);
    /* With no context the owner's is changed (memory/mem_states, no_ctx). */
    v = 0;
    EXPECT(mc_pointer_set_attribute(nullptr, (void *)PIECE, MC_POINTER_ATTR_SYNC_MEMOPS, &v) ==
           MC_OK);
    EXPECT(get64(ctx, PIECE, MC_POINTER_ATTR_SYNC_MEMOPS, MC_OK) == 0xa5a5a5a500000000ULL);
    EXPECT(mc_pointer_set_attribute(nullptr, (void *)0x1000, MC_POINTER_ATTR_SYNC_MEMOPS, &v) ==
           MC_EINVAL);
    EXPECT(get64(&other, HOST, MC_POINTER_ATTR_MEMORY_TYPE, MC_EINVAL) == 0xa5a5a5a5a5a5a5a5ULL);

    mc__ptr_index_drop(ctx);
    EXPECT(get64(&other, PIECE, MC_POINTER_ATTR_MEMORY_TYPE, MC_EINVAL) == 0xa5a5a5a5a5a5a5a5ULL);
}

int main(void) {
    mc_ctx_t *ctx = make_ctx();

    mc__process_ready(); /* the contexts below are built by hand */

    test_device_piece(ctx);
    test_host(ctx);
    test_managed(ctx);
    test_batch(ctx);
    test_ids(ctx);
    test_sync_memops(ctx);
    test_xctx(ctx);
    test_host_flags(ctx);
    test_pitch(ctx);
    EXPECT(mc_pointer_get_attribute(nullptr, (void *)PIECE, MC_POINTER_ATTR_MAPPED, &failures) ==
           MC_EINVAL);

    free(ctx->allocs);
    free(ctx->blocks);
    free(ctx);

    if (failures != 0) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    puts("mc_pointer_test: ok");
    return 0;
}
