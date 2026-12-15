/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/memops.c — stream memory operations: a write or a wait on a 32- or
 * 64-bit cell, ordered in a stream, singly or as a batch, and the attach call.
 *
 * libcuda, measured on an A2 (615.71.09; libcuda-research probes/stream/memops
 * and wait):
 *   - a write is a MEMBAR, then a release of the value to the cell with no
 *     WFI; a wait is an acquire of the cell against the value, with the
 *     acquire-switch bit; the 64-bit forms set the payload-size bit;
 *   - a batch is one submission: every op in order, a MEMBAR before each
 *     write, the stream's own release last; one GPFIFO entry for the batch;
 *   - the flags a write takes: none (NO_MEMORY_BARRIER and undefined bits are
 *     INVALID_VALUE); a wait takes GEQ, EQ, AND and NOR, and FLUSH, which is
 *     NOT_SUPPORTED on the A2 (it cannot flush remote writes); any other bit is
 *     INVALID_VALUE;
 *   - a batch takes flags 0 and a count of at most 255; an unknown op type, and
 *     op type 8 (ATOMIC_REDUCTION, not in the pinned cuda.h), is INVALID_VALUE;
 *     BARRIER (SYS) is SUCCESS and submits a MEMBAR; FLUSH_REMOTE_WRITES is
 *     NOT_SUPPORTED on the A2;
 *   - attach on device memory, pinned or not, is INVALID_VALUE whatever its
 *     flags; an unknown flag is INVALID_VALUE.
 */

#include "channel/submit.h"
#include "context/context.h"
#include "hal/methods.h"
#include "memory/alloc.h"
#include "memory/block.h"
#include "stream/stream.h"

#include <mc/mc.h>

#include <stdint.h>

/* The wait's condition is its low two bits (GEQ 0, EQ 1, AND 2, NOR 3); FLUSH is bit 30. */
#define WAIT_COND_MASK 0x3u

/* Pushbuffer bytes of one write (a MEMBAR and a release) and one wait (an
 * acquire): 5 and 6 words of 4 bytes, with the write's release. */
#define WRITE_BYTES (4u * (5u + 6u))
#define WAIT_BYTES (4u * 6u)
#define MEMBAR_BYTES (4u * 5u)

static bool is_write(unsigned int op) {
    return op == MC_STREAM_MEM_OP_WRITE_VALUE_32 || op == MC_STREAM_MEM_OP_WRITE_VALUE_64;
}

static bool is_barrier(unsigned int op) {
    return op == MC_STREAM_MEM_OP_BARRIER;
}

static bool is_wide(unsigned int op) {
    return op == MC_STREAM_MEM_OP_WRITE_VALUE_64 || op == MC_STREAM_MEM_OP_WAIT_VALUE_64;
}

/* MC_OK for an op libmc submits; MC_EINVAL for a flag or type libcuda refuses;
 * MC_EUNSUPPORTED for FLUSH_REMOTE_WRITES, which the board cannot do. */
static mc_status_t check_op(const mc_stream_batch_mem_op_t *op) {
    switch (op->operation) {
    case MC_STREAM_MEM_OP_WRITE_VALUE_32:
    case MC_STREAM_MEM_OP_WRITE_VALUE_64:
        return op->flags == MC_STREAM_WRITE_VALUE_DEFAULT ? MC_OK : MC_EINVAL;
    case MC_STREAM_MEM_OP_WAIT_VALUE_32:
    case MC_STREAM_MEM_OP_WAIT_VALUE_64:
        if ((op->flags & ~(WAIT_COND_MASK | MC_STREAM_WAIT_VALUE_FLUSH)) != 0) {
            return MC_EINVAL;
        }

        /* measured: A2 615.71.09; varies with the board's CAN_FLUSH_REMOTE_WRITES */
        return (op->flags & MC_STREAM_WAIT_VALUE_FLUSH) != 0 ? MC_EUNSUPPORTED : MC_OK;
    case MC_STREAM_MEM_OP_BARRIER:
        /* measured: A2 615.71.09; varies with the barrier flags (only SYS, flags 0, is measured) */
        return op->flags == 0 ? MC_OK : MC_EINVAL;
    case MC_STREAM_MEM_OP_FLUSH_REMOTE_WRITES:
        /* measured: A2 615.71.09; varies with the board's CAN_FLUSH_REMOTE_WRITES */
        return MC_EUNSUPPORTED;
    case MC_STREAM_MEM_OP_ATOMIC_REDUCTION:
        /* measured: A2 615.71.09; varies with the pinned cuda.h, which does not name type 8 */
        return MC_EINVAL;
    default:
        return MC_EINVAL;
    }
}

/* measured: A2 615.71.09; varies with the board's NOR support */
static enum mc_sem_cond wait_cond(unsigned int flags) {
    switch (flags & WAIT_COND_MASK) {
    case MC_STREAM_WAIT_VALUE_EQ:
        return MC_SEM_EQ;
    case MC_STREAM_WAIT_VALUE_AND:
        return MC_SEM_AND;
    case MC_STREAM_WAIT_VALUE_NOR:
        return MC_SEM_NOR;
    default:
        return MC_SEM_GEQ;
    }
}

/* The GPU VA a stream memory op names, or MC_EINVAL for a cell libcuda refuses.
 * The cell must be aligned to its width and lie in a live block piece with the
 * op's bytes inside the block (measured, libcuda-research stream/memops: a
 * misaligned cell, a host or freed address, and a 64-bit op crossing the block's
 * end are INVALID_VALUE; a cell past its allocation but inside its block is
 * accepted).  The block is reached through its alias, since a semaphore's
 * address field is 40 bits (NVC56F_SEM_ADDR_HI is 7:0). */
static mc_status_t sema_va(mc_ctx_t *ctx, const void *addr, bool wide, uint64_t *out) {
    NvU64 va = (uintptr_t)addr;
    NvU64 off;
    mc_alloc_t *a;
    const mc_block_t *b;
    NvU64 alias;

    if ((va & (wide ? 7u : 3u)) != 0) {
        return MC_EINVAL;
    }

    a = mc__alloc_table_find(ctx, addr, &off);
    if (a == nullptr || (a->kind != MC_ALLOC_DEVICE_BLOCK && a->kind != MC_ALLOC_HOST_BLOCK)) {
        return MC_EINVAL;
    }

    b = mc__block_at(ctx, a->block);
    if (va - b->va + (wide ? 8u : 4u) > b->size) {
        return MC_EINVAL;
    }

    alias = mc__alloc_alias(ctx, a);
    if (alias == 0) {
        return MC_EALLOC;
    }

    *out = alias + (va - b->va);
    return MC_OK;
}

/* Submit `count` checked ops as one submission on the stream: the stream's
 * waits first, then the ops in order, then the release that retires it.  A
 * batch of no ops is a MEMBAR and the release, as libcuda submits it. */
static mc_status_t submit(mc_stream_t *s, unsigned int count, const mc_stream_batch_mem_op_t *ops) {
    mc_channel_t *ch = s->last.ch != nullptr ? (mc_channel_t *)s->last.ch : mc__stream_gr(s);
    uint64_t vas[MC_STREAM_BATCH_MEM_OP_MAX];
    uint32_t payload;
    uint32_t *pb;
    uint32_t bytes = count == 0 ? MEMBAR_BYTES : 0;
    mc_status_t rc;

    if (ch == nullptr) {
        return MC_EINTERNAL;
    }

    for (unsigned int i = 0; i < count; i++) {
        if (is_barrier(ops[i].operation)) {
            bytes += MEMBAR_BYTES;
            continue;
        }

        rc = sema_va(s->ctx, ops[i].addr, is_wide(ops[i].operation), &vas[i]);
        if (rc != MC_OK) {
            return rc;
        }

        bytes += is_write(ops[i].operation) ? WRITE_BYTES : WAIT_BYTES;
    }

    pb = mc__stream_begin_bytes(s, ch, bytes + MC_PB_SUBMIT_BYTES, &payload);
    if (pb == nullptr) {
        rc = mc__channel_fault_status(ch);
        return rc != MC_OK ? rc : MC_EINTERNAL;
    }

    if (count == 0) {
        pb = mc__write_membar(pb, ch->subchannel);
    }

    for (unsigned int i = 0; i < count; i++) {
        const mc_stream_batch_mem_op_t *op = &ops[i];
        uint64_t va = vas[i];

        if (is_barrier(op->operation)) {
            pb = mc__write_membar(pb, ch->subchannel);
        } else if (is_write(op->operation)) {
            pb = mc__write_membar(pb, ch->subchannel);
            pb = mc__write_sem_value(pb, ch->subchannel, va, op->value, is_wide(op->operation));
        } else {
            pb = mc__write_sem_wait(pb, ch->subchannel, va, op->value, is_wide(op->operation),
                                    wait_cond(op->flags));
        }
    }

    pb = mc__write_sem_release(pb, ch->subchannel, ch->sema_gpu_va, payload);
    return mc__channel_publish(ch, pb, s->ctx->vf_doorbell);
}

/* A single op: checked, then submitted as a batch of one. */
static mc_status_t single(mc_ctx_t *ctx, mc_stream_t *stream, const mc_stream_batch_mem_op_t *op) {
    mc_stream_t *s;
    mc_status_t rc;

    ctx = mc__stream_ctx(ctx, stream);

    MC_CTX_REQUIRED(ctx);
    if (op->addr == nullptr || mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    rc = check_op(op);
    if (rc != MC_OK) {
        return rc;
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    return submit(s, 1, op);
}

mc_status_t mc_stream_write_value32(mc_ctx_t *ctx, mc_stream_t *stream, void *addr, uint32_t value,
                                    unsigned int flags) {
    mc_stream_batch_mem_op_t op = {MC_STREAM_MEM_OP_WRITE_VALUE_32, addr, value, flags};

    return single(ctx, stream, &op);
}

mc_status_t mc_stream_write_value64(mc_ctx_t *ctx, mc_stream_t *stream, void *addr, uint64_t value,
                                    unsigned int flags) {
    mc_stream_batch_mem_op_t op = {MC_STREAM_MEM_OP_WRITE_VALUE_64, addr, value, flags};

    return single(ctx, stream, &op);
}

mc_status_t mc_stream_wait_value32(mc_ctx_t *ctx, mc_stream_t *stream, void *addr, uint32_t value,
                                   unsigned int flags) {
    mc_stream_batch_mem_op_t op = {MC_STREAM_MEM_OP_WAIT_VALUE_32, addr, value, flags};

    return single(ctx, stream, &op);
}

mc_status_t mc_stream_wait_value64(mc_ctx_t *ctx, mc_stream_t *stream, void *addr, uint64_t value,
                                   unsigned int flags) {
    mc_stream_batch_mem_op_t op = {MC_STREAM_MEM_OP_WAIT_VALUE_64, addr, value, flags};

    return single(ctx, stream, &op);
}

mc_status_t mc_stream_batch_mem_op(mc_ctx_t *ctx, mc_stream_t *stream, unsigned int count,
                                   mc_stream_batch_mem_op_t *ops, unsigned int flags) {
    mc_stream_t *s;
    mc_status_t rc;

    ctx = mc__stream_ctx(ctx, stream);

    MC_CTX_REQUIRED(ctx);
    if (mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    if (flags != 0 || count > MC_STREAM_BATCH_MEM_OP_MAX || (count > 0 && ops == nullptr)) {
        return MC_EINVAL;
    }

    for (unsigned int i = 0; i < count; i++) {
        rc = check_op(&ops[i]);
        if (rc != MC_OK) {
            return rc;
        }

        if (!is_barrier(ops[i].operation) && ops[i].addr == nullptr) {
            return MC_EINVAL;
        }
    }

    s = mc__stream_resolve(ctx, stream);
    if (s == nullptr) {
        return MC_EINTERNAL;
    }

    return submit(s, count, ops);
}

/* cuStreamAttachMemAsync, as libcuda answers it on the A2 (libcuda-research stream/wait and
 * stream/memops): a managed allocation attaches (SUCCESS, no driver call, length 4096 and
 * the whole allocation); pageable host memory attaches with length 4096 and with length 0, on
 * the NULL stream too (SUCCESS); device and pinned host memory, registered host memory (by its
 * host or its device address) and a NULL address are INVALID_VALUE.  Flags must be one of
 * GLOBAL, HOST and SINGLE (INVALID_VALUE for 0x8).  The association is host-side and nothing is
 * submitted.  Pageable memory is taken as the GPU's only when the device reports
 * PAGEABLE_MEMORY_ACCESS (ctx->uvm_pageable); without it the answer is not measured and is
 * refused. */
mc_status_t mc_stream_attach_mem_async(mc_ctx_t *ctx, mc_stream_t *stream, void *addr,
                                       size_t length, unsigned int flags) {
    mc_alloc_t *a;
    NvU64 off;

    ctx = mc__stream_ctx(ctx, stream);

    MC_CTX_REQUIRED(ctx);
    (void)length;

    if (addr == nullptr || mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    if (flags != MC_STREAM_ATTACH_GLOBAL && flags != MC_STREAM_ATTACH_HOST &&
        flags != MC_STREAM_ATTACH_SINGLE) {
        return MC_EINVAL;
    }

    /* SINGLE on the NULL stream is MC_EINVAL, as libcuda's INVALID_VALUE (stream/stream_claims,
     * cuStreamAttachMemAsync/null_single).  The legacy and per-thread handles are not measured
     * and pass. */
    if (flags == MC_STREAM_ATTACH_SINGLE && stream == nullptr) {
        return MC_EINVAL;
    }

    a = mc__alloc_table_find(ctx, addr, &off);
    if (a != nullptr) {
        return a->kind == MC_ALLOC_MANAGED ? MC_OK : MC_EINVAL;
    }

    return ctx->uvm_pageable ? MC_OK : MC_EINVAL;
}
