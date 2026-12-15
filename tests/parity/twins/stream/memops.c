/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memops.mc.c — libmc's twin of memops.c, with the same labels.
 *
 *   cuMemAlloc               ->  mc_malloc_device
 *   cuMemsetD32Async         ->  mc_memcpy_async (libmc has no memset: a copy of the
 *                                same 8 bytes from host memory, ordered the same)
 *   cuStreamWriteValue32/64  ->  mc_stream_write_value32/64
 *   cuStreamWaitValue32/64   ->  mc_stream_wait_value32/64
 *   cuStreamBatchMemOp       ->  mc_stream_batch_mem_op
 *   cuStreamAttachMemAsync   ->  mc_stream_attach_mem_async
 *
 * The attribute queries of the probe are printed by the probe only: libmc does not
 * query them, and the flags they gate are compared as statuses.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FILL_BYTES (1u << 30)
#define BATCH_MAX 255

static uint32_t hostStatic[4];

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *s;
    void *cellA;
    void *cellB;
    void *cell3;
    void *cell64;
    void *spin;
    void *h8;
    void *big;
    void *big4;
    void *big4b;
    void *big4c;
    void *big2a;
    void *big2b;
    void *big2c;
    void *tiny;
    void *freed;
    void *hostPinned;
    void *hostReg;
    uint64_t regVa;
    void *hostPageable;
    mc_stream_batch_mem_op_t ops[BATCH_MAX];
    mc_status_t rc;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, FILL_BYTES, &spin) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, 8, &h8) == MC_OK);
    hostPageable = malloc(4096);
    PARITY_CHECK(hostPageable != nullptr);

    /* 1. UVM mapping: a cell's block at its allocation. */
    PARITY_SECTION("cuMemAlloc/cell8/first") {
        PARITY_CHECK(mc_malloc_device(ctx, 8, &cellA) == MC_OK);
    }

    PARITY_SECTION("cuMemAlloc/cell8/second") {
        PARITY_CHECK(mc_malloc_device(ctx, 8, &cellB) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/cell_first_use") {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, cellA, 2u, MC_STREAM_WRITE_VALUE_DEFAULT) ==
                     MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/cell_second_block_member") {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, cellB, 2u, MC_STREAM_WRITE_VALUE_DEFAULT) ==
                     MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/cell_again") {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, cellA, 2u, MC_STREAM_WRITE_VALUE_DEFAULT) ==
                     MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    /* A cell allocated and first used by a copy rather than a stream write. */
    PARITY_SECTION("cuMemAlloc/cell8/third") {
        PARITY_CHECK(mc_malloc_device(ctx, 8, &cell3) == MC_OK);
    }

    PARITY_SECTION("cuMemsetD32Async/third_cell") {
        PARITY_CHECK(mc_memcpy_async(ctx, cell3, h8, 8, s) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/third_cell_after_memset") {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, cell3, 2u, MC_STREAM_WRITE_VALUE_DEFAULT) ==
                     MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    PARITY_CHECK(mc_malloc_device(ctx, 8, &cell64) == MC_OK);
    PARITY_CHECK(mc_stream_write_value64(ctx, s, cell64, 9ull, MC_STREAM_WRITE_VALUE_DEFAULT) ==
                 MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    /* 2. Write flags. */
    PARITY_SECTION("cuStreamWriteValue32/no_memory_barrier") {
        rc = mc_stream_write_value32(ctx, s, cellA, 2u, MC_STREAM_WRITE_VALUE_NO_MEMORY_BARRIER);
    }

    PARITY_RESULT("cuStreamWriteValue32/no_memory_barrier", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWriteValue64/no_memory_barrier") {
        rc = mc_stream_write_value64(ctx, s, cell64, 9ull, MC_STREAM_WRITE_VALUE_NO_MEMORY_BARRIER);
    }

    PARITY_RESULT("cuStreamWriteValue64/no_memory_barrier", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWriteValue32/flags_undefined") {
        rc = mc_stream_write_value32(ctx, s, cellA, 2u, 0x2u);
    }

    PARITY_RESULT("cuStreamWriteValue32/flags_undefined", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWriteValue64/flags_undefined") {
        rc = mc_stream_write_value64(ctx, s, cell64, 9ull, 0x2u);
    }

    PARITY_RESULT("cuStreamWriteValue64/flags_undefined", "%s", parity_mc_status(rc));

    /* 3. Wait conditions. */
    PARITY_SECTION("cuStreamWaitValue32/geq") {
        rc = mc_stream_wait_value32(ctx, s, cellA, 2u, MC_STREAM_WAIT_VALUE_GEQ);
    }

    PARITY_RESULT("cuStreamWaitValue32/geq", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue32/and") {
        rc = mc_stream_wait_value32(ctx, s, cellA, 2u, MC_STREAM_WAIT_VALUE_AND);
    }

    PARITY_RESULT("cuStreamWaitValue32/and", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue32/nor") {
        rc = mc_stream_wait_value32(ctx, s, cellA, 0u, MC_STREAM_WAIT_VALUE_NOR);
    }

    PARITY_RESULT("cuStreamWaitValue32/nor", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue32/flush") {
        rc = mc_stream_wait_value32(ctx, s, cellA, 2u,
                                    MC_STREAM_WAIT_VALUE_EQ | MC_STREAM_WAIT_VALUE_FLUSH);
    }

    PARITY_RESULT("cuStreamWaitValue32/flush", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue32/flags_undefined") {
        rc = mc_stream_wait_value32(ctx, s, cellA, 2u, 0x4u);
    }

    PARITY_RESULT("cuStreamWaitValue32/flags_undefined", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue64/geq") {
        rc = mc_stream_wait_value64(ctx, s, cell64, 9ull, MC_STREAM_WAIT_VALUE_GEQ);
    }

    PARITY_RESULT("cuStreamWaitValue64/geq", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue64/and") {
        rc = mc_stream_wait_value64(ctx, s, cell64, 8ull, MC_STREAM_WAIT_VALUE_AND);
    }

    PARITY_RESULT("cuStreamWaitValue64/and", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue64/nor") {
        rc = mc_stream_wait_value64(ctx, s, cell64, 0ull, MC_STREAM_WAIT_VALUE_NOR);
    }

    PARITY_RESULT("cuStreamWaitValue64/nor", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue64/flags_undefined") {
        rc = mc_stream_wait_value64(ctx, s, cell64, 9ull, 0x4u);
    }

    PARITY_RESULT("cuStreamWaitValue64/flags_undefined", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    /* 4. Batches. */
    PARITY_SECTION("cuStreamBatchMemOp/count_zero") {
        rc = mc_stream_batch_mem_op(ctx, s, 0, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/count_zero", "%s", parity_mc_status(rc));
    for (int i = 0; i < BATCH_MAX; i++) {
        ops[i].operation = MC_STREAM_MEM_OP_WRITE_VALUE_32;
        ops[i].addr = cellA;
        ops[i].value = 2u;
        ops[i].flags = MC_STREAM_WRITE_VALUE_DEFAULT;
    }

    PARITY_SECTION("cuStreamBatchMemOp/count_255") {
        rc = mc_stream_batch_mem_op(ctx, s, BATCH_MAX, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/count_255", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_SECTION("cuStreamBatchMemOp/count_256") {
        rc = mc_stream_batch_mem_op(ctx, s, BATCH_MAX + 1, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/count_256", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamBatchMemOp/flags_nonzero") {
        rc = mc_stream_batch_mem_op(ctx, s, 1, ops, 1u);
    }

    PARITY_RESULT("cuStreamBatchMemOp/flags_nonzero", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    memset(ops, 0, sizeof(ops));
    ops[0].operation = MC_STREAM_MEM_OP_WRITE_VALUE_64;
    ops[0].addr = cell64;
    ops[0].value = 9ull;
    ops[0].flags = MC_STREAM_WRITE_VALUE_DEFAULT;
    ops[1].operation = MC_STREAM_MEM_OP_WAIT_VALUE_64;
    ops[1].addr = cell64;
    ops[1].value = 9ull;
    ops[1].flags = MC_STREAM_WAIT_VALUE_EQ;
    ops[2].operation = MC_STREAM_MEM_OP_WAIT_VALUE_32;
    ops[2].addr = cellA;
    ops[2].value = 2u;
    ops[2].flags = MC_STREAM_WAIT_VALUE_GEQ;
    ops[3].operation = MC_STREAM_MEM_OP_WRITE_VALUE_32;
    ops[3].addr = cellB;
    ops[3].value = 2u;
    ops[3].flags = MC_STREAM_WRITE_VALUE_DEFAULT;
    PARITY_SECTION("cuStreamBatchMemOp/mixed_widths") {
        rc = mc_stream_batch_mem_op(ctx, s, 4, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/mixed_widths", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    ops[0].flags = MC_STREAM_WRITE_VALUE_NO_MEMORY_BARRIER;
    PARITY_SECTION("cuStreamBatchMemOp/no_memory_barrier") {
        rc = mc_stream_batch_mem_op(ctx, s, 1, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/no_memory_barrier", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    memset(ops, 0, sizeof(ops));
    ops[0].operation = 0;
    PARITY_SECTION("cuStreamBatchMemOp/unknown_op") {
        rc = mc_stream_batch_mem_op(ctx, s, 1, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/unknown_op", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    /* The other op types, each alone, as the probe has them. */
    memset(ops, 0, sizeof(ops));
    ops[0].operation = MC_STREAM_MEM_OP_BARRIER;
    PARITY_SECTION("cuStreamBatchMemOp/barrier") {
        rc = mc_stream_batch_mem_op(ctx, s, 1, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/barrier", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    memset(ops, 0, sizeof(ops));
    ops[0].operation = MC_STREAM_MEM_OP_FLUSH_REMOTE_WRITES;
    PARITY_SECTION("cuStreamBatchMemOp/flush_remote_writes") {
        rc = mc_stream_batch_mem_op(ctx, s, 1, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/flush_remote_writes", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    memset(ops, 0, sizeof(ops));
    ops[0].operation = 8; /* MC_STREAM_MEM_OP_ATOMIC_REDUCTION: not in the pinned cuda.h */
    PARITY_SECTION("cuStreamBatchMemOp/atomic_reduction") {
        rc = mc_stream_batch_mem_op(ctx, s, 1, ops, 0);
    }

    PARITY_RESULT("cuStreamBatchMemOp/atomic_reduction", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);

    /* 5. cuStreamAttachMemAsync on memory that is not managed.  libmc has no
     * managed memory; pinned and device memory are refused as libcuda refuses
     * them, and pageable host memory (which libcuda accepts) is a gap. */
    PARITY_CHECK(mc_malloc_host(ctx, 4096, &hostPinned) == MC_OK);
    PARITY_SECTION("cuStreamAttachMemAsync/device_global") {
        rc = mc_stream_attach_mem_async(ctx, s, cellA, 8, MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/device_global", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/device_single") {
        rc = mc_stream_attach_mem_async(ctx, s, cellA, 8, MC_STREAM_ATTACH_SINGLE);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/device_single", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/pinned_host") {
        rc = mc_stream_attach_mem_async(ctx, s, hostPinned, 4096, MC_STREAM_ATTACH_HOST);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/pinned_host", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/pageable_host") {
        /* libcuda accepts pageable host memory; libmc does not (a gap) */
        rc = mc_stream_attach_mem_async(ctx, s, hostPageable, 4096, MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/pageable_host", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/pageable_length_zero") {
        rc = mc_stream_attach_mem_async(ctx, s, hostPageable, 0, MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/pageable_length_zero", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/flags_undefined") {
        rc = mc_stream_attach_mem_async(ctx, s, hostPageable, 4096, 0x8u);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/flags_undefined", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/null_stream") {
        rc = mc_stream_attach_mem_async(ctx, nullptr, hostPageable, 4096, MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/null_stream", "%s", parity_mc_status(rc));
    /* Registered host memory, by its host and by its device address, and a NULL address. */
    hostReg = aligned_alloc(4096, 4096);
    PARITY_CHECK(hostReg != nullptr);
    PARITY_CHECK(mc_host_register(ctx, hostReg, 4096, 0) == MC_OK);
    PARITY_CHECK(mc_gpu_va(ctx, hostReg, 0, &regVa) == MC_OK);
    PARITY_SECTION("cuStreamAttachMemAsync/registered_host") {
        rc = mc_stream_attach_mem_async(ctx, s, hostReg, 4096, MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/registered_host", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/registered_devptr") {
        rc = mc_stream_attach_mem_async(ctx, s, (void *)(uintptr_t)regVa, 4096,
                                        MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/registered_devptr", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/null_address") {
        rc = mc_stream_attach_mem_async(ctx, s, nullptr, 4096, MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/null_address", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_CHECK(mc_host_unregister(ctx, hostReg) == MC_OK);
    free(hostReg);

    /* 6. Large allocations: a cell in the first 2 MiB chunk, a second cell in
     * that chunk, and one in a later chunk; then the same in a 4 GiB block. */
    PARITY_SECTION("cuMemAlloc/large256/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 256u << 20, &big) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large256_first_chunk") {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, big, 2u, MC_STREAM_WRITE_VALUE_DEFAULT) ==
                     MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large256_same_chunk") {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, (char *)big + 4096, 2u,
                                             MC_STREAM_WRITE_VALUE_DEFAULT) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large256_later_chunk") {
        PARITY_CHECK(mc_stream_write_value32(ctx, s, (char *)big + (200ull << 20), 2u,
                                             MC_STREAM_WRITE_VALUE_DEFAULT) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_SECTION("cuMemAlloc/large4g/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 4ull << 30, &big4) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large4g_first_chunk") {
        rc = mc_stream_write_value32(ctx, s, big4, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/large4g_first_chunk", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWriteValue32/large4g_later_chunk") {
        rc = mc_stream_write_value32(ctx, s, (char *)big4 + (3ull << 30), 2u,
                                     MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/large4g_later_chunk", "%s", parity_mc_status(rc));
    rc = mc_stream_synchronize(ctx, s);
    PARITY_RESULT("cuStreamSynchronize/after_large", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemAlloc/large4g_second/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 4ull << 30, &big4b) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large4g_second_first_chunk") {
        rc = mc_stream_write_value32(ctx, s, big4b, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/large4g_second_first_chunk", "%s", parity_mc_status(rc));
    rc = mc_stream_synchronize(ctx, s);
    PARITY_RESULT("cuStreamSynchronize/after_second_large", "%s", parity_mc_status(rc));
    /* Overflow placement: a third 4 GiB block (a second overflow), then 2 GiB blocks. */
    PARITY_SECTION("cuMemAlloc/large4g_third/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 4ull << 30, &big4c) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large4g_third_first_chunk") {
        rc = mc_stream_write_value32(ctx, s, big4c, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/large4g_third_first_chunk", "%s", parity_mc_status(rc));
    rc = mc_stream_synchronize(ctx, s);
    PARITY_RESULT("cuStreamSynchronize/after_third_large", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_free(ctx, big4c) == MC_OK);
    PARITY_SECTION("cuMemAlloc/large2g_a/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 2ull << 30, &big2a) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large2g_a_first_chunk") {
        rc = mc_stream_write_value32(ctx, s, big2a, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/large2g_a_first_chunk", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemAlloc/large2g_b/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 2ull << 30, &big2b) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large2g_b_first_chunk") {
        rc = mc_stream_write_value32(ctx, s, big2b, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/large2g_b_first_chunk", "%s", parity_mc_status(rc));
    rc = mc_stream_synchronize(ctx, s);
    PARITY_RESULT("cuStreamSynchronize/after_2g", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_free(ctx, big2b) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big4b) == MC_OK);
    PARITY_SECTION("cuMemAlloc/large2g_c/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 2ull << 30, &big2c) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/large2g_c_first_chunk") {
        rc = mc_stream_write_value32(ctx, s, big2c, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/large2g_c_first_chunk", "%s", parity_mc_status(rc));
    rc = mc_stream_synchronize(ctx, s);
    PARITY_RESULT("cuStreamSynchronize/after_2g_c", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_free(ctx, big2c) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big2a) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big4) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big) == MC_OK);

    /* 7. Invalid cells.  Last: a faulting write may poison the channel. */
    PARITY_SECTION("cuStreamWriteValue32/misaligned_2") {
        rc = mc_stream_write_value32(ctx, s, (char *)cellA + 2, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/misaligned_2", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWriteValue64/misaligned_4") {
        rc = mc_stream_write_value64(ctx, s, (char *)cell64 + 4, 9ull,
                                     MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue64/misaligned_4", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWriteValue32/host_pageable") {
        rc = mc_stream_write_value32(ctx, s, hostPageable, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/host_pageable", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWriteValue32/host_static") {
        rc = mc_stream_write_value32(ctx, s, hostStatic, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/host_static", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemAlloc/tiny4/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 4, &tiny) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue64/tiny4_tail") {
        rc = mc_stream_write_value64(ctx, s, tiny, 9ull, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue64/tiny4_tail", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemAlloc/freed/alloc") {
        PARITY_CHECK(mc_malloc_device(ctx, 8, &freed) == MC_OK);
        PARITY_CHECK(mc_free(ctx, freed) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/freed_cell") {
        rc = mc_stream_write_value32(ctx, s, freed, 2u, MC_STREAM_WRITE_VALUE_DEFAULT);
    }

    PARITY_RESULT("cuStreamWriteValue32/freed_cell", "%s", parity_mc_status(rc));
    rc = mc_stream_synchronize(ctx, s);
    PARITY_RESULT("cuStreamSynchronize/after_invalid", "%s", parity_mc_status(rc));

    /* The last 4 bytes of tiny4's 2 MiB block: a 64-bit write runs past its end into the
     * next block, which is another allocation in libcuda's layout, so only this one is measured. */
    {
        uintptr_t blockEnd = ((uintptr_t)tiny | 0x1fffffull) + 1;
        PARITY_SECTION("cuStreamWriteValue64/block_last_4") {
            rc = mc_stream_write_value64(ctx, s, (void *)(blockEnd - 4), 9ull,
                                         MC_STREAM_WRITE_VALUE_DEFAULT);
        }

        PARITY_RESULT("cuStreamWriteValue64/block_last_4", "%s", parity_mc_status(rc));
        rc = mc_stream_synchronize(ctx, s);
        PARITY_RESULT("cuStreamSynchronize/after_block_end", "%s", parity_mc_status(rc));
    }

    PARITY_CHECK(mc_free(ctx, hostPinned) == MC_OK);
    free(hostPageable);
    PARITY_CHECK(mc_free(ctx, cell64) == MC_OK);
    PARITY_CHECK(mc_free(ctx, cell3) == MC_OK);
    PARITY_CHECK(mc_free(ctx, cellB) == MC_OK);
    PARITY_CHECK(mc_free(ctx, cellA) == MC_OK);
    PARITY_CHECK(mc_free(ctx, tiny) == MC_OK);
    PARITY_CHECK(mc_free(ctx, h8) == MC_OK);
    PARITY_CHECK(mc_free(ctx, spin) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
