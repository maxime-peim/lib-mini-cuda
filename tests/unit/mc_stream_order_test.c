/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_stream_order_test — how stream/stream.c orders a stream's work across the
 * pool's channels: a submission on another channel than the stream's last
 * waits for it, a passed point is not waited for, mc_stream_wait_event
 * submits nothing and its wait leads the stream's next submission, an event
 * recorded meanwhile carries the wait, and a ninth wait held submits the eight
 * before it (libcuda-research stream/wait, stream/pool_map).  The NULL stream and
 * a blocking or per-thread stream wait for each other's pending work (the blocking
 * order); a non-blocking stream and two blocking streams do not; legacy is the NULL
 * stream; a thread's per-thread stream is made once per context.
 * No GPU: the pool's channels are fakes whose semaphores, USERD, GPFIFO and
 * pushbuffers are host memory; the test plays the GPU by advancing a
 * semaphore.  Each wait is read back from the channel's dependency record.
 */

#include "base/limits.h"
#include "channel/channel.h"
#include "channel/pool.h"
#include "channel/submit.h"
#include "context/context.h"
#include "gpu/process.h"
#include "gpu/vaspace.h"
#include "hal/methods.h"
#include "hal/registry.h"
#include "memory/alloc.h"
#include "memory/block.h"
#include "stream/stream.h"
#include "stream/timing.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define EXPECT(cond, ...)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define CHANNELS (MC_POOL_GR_CHANNELS + 2 * MC_POOL_COPY_CHANNELS)

/* Each channel's host memory. */
struct backing {
    uint32_t sema;
    NvNotification notifier;
    uint32_t userd[128];
    uint32_t gpfifo[MC_GPFIFO_ENTRIES * 2];
    uint32_t pb[MC_PB_SIZE / sizeof(uint32_t)];
};

static mc_ctx_t ctx;
static mc_pool_t pool;
static struct backing *mem;
static mc_stream_t default_stream;
static uint64_t timing_mem[8192]; /* 64 KiB: the slots of the host timing block */
static uint64_t serial_seq;

static mc_channel_t *chan(int k) {
    return &pool.ch[k];
}

static void retire(int k) {
    mem[k].sema = pool.ch[k].sema_payload;
}

/* The waits submission `payload` of channel `k` holds: does it wait for
 * `on` at `at`? */
static bool waits(int k, uint32_t payload, const mc_channel_t *on, uint32_t at) {
    const mc_channel_t *ch = chan(k);
    uint32_t slot = payload % MC_CHANNEL_SLOTS;

    for (uint32_t i = 0; i < ch->n_deps[slot]; i++) {
        if (ch->deps[slot][i].on == on && ch->deps[slot][i].payload == at) {
            return true;
        }
    }

    return false;
}

static uint32_t n_waits(int k, uint32_t payload) {
    return chan(k)->n_deps[payload % MC_CHANNEL_SLOTS];
}

/* One piece of the stream's work on channel `k`, as a memset makes it: the
 * stream's prologue, then a release.  Its payload. */
static uint32_t work(mc_stream_t *s, int k) {
    mc_channel_t *ch = chan(k);
    uint32_t payload = 0;
    uint32_t *pb = mc__stream_begin(s, ch, &payload);

    EXPECT(pb != nullptr, "begin on channel %d", k);
    pb = mc__write_sem_release(pb, ch->subchannel, ch->sema_gpu_va, payload);
    EXPECT(mc__channel_publish(ch, pb, nullptr) == MC_OK, "publish on channel %d", k);
    return payload;
}

static uint32_t queued_total(void) {
    uint32_t n = 0;

    for (int k = 0; k < CHANNELS; k++) {
        n += pool.ch[k].sema_payload;
    }

    return n;
}

static void setup(const mc_arch_desc_t *arch) {
    mem = calloc(CHANNELS, sizeof(*mem));
    pool.ch = calloc(CHANNELS, sizeof(*pool.ch));
    if (mem == nullptr || pool.ch == nullptr || mc__pool_pick_init(&pool, 2) != 0) {
        printf("FAIL: out of memory\n");
        exit(1);
    }

    pool.count = CHANNELS;
    for (int k = 0; k < CHANNELS; k++) {
        mc_channel_t *ch = &pool.ch[k];

        ch->arch = arch;
        ch->h_channel = 0xc000 + (NvU32)k;
        ch->sema_ptr = &mem[k].sema;
        ch->sema_gpu_va = 0x100000000ULL + (NvU64)k * 0x1000;
        ch->error_notifier = &mem[k].notifier;
        ch->userd_cpu = mem[k].userd;
        ch->gpfifo_ring = mem[k].gpfifo;
        ch->gpfifo_entries = MC_GPFIFO_ENTRIES;
        ch->pb_cpu = mem[k].pb;
        ch->pb_gpu_va = 0x200000000ULL + (NvU64)k * MC_PB_SIZE;
    }

    ctx.arch = arch;
    ctx.pool = &pool;
    ctx.serial = ++serial_seq;
    /* Each backend starts with a fresh default stream: its last point is the previous
     * backend's channel, freed by teardown. */
    memset(&default_stream, 0, sizeof(default_stream));
    default_stream.ctx = &ctx;
    default_stream.gr = chan(0);
    ctx.default_stream = &default_stream;
    mc__timing_attach_host(&ctx, timing_mem);
}

static void teardown(void) {
    mc__timing_fini(&ctx);
    while (ctx.streams != nullptr) {
        mc_stream_t *s = ctx.streams;

        ctx.streams = s->next;
        free(s);
    }

    free(pool.used);
    free(pool.ch);
    free(mem);
}

/* A stream's submission on another channel waits for its last one, unless
 * that has passed. */
static void test_cross_channel(void) {
    mc_stream_t *s = nullptr;
    uint32_t a;
    uint32_t b;
    int copy = MC_POOL_GR_CHANNELS; /* copy TSG B's channel 0 */

    EXPECT(mc_stream_create(&ctx, &s) == MC_OK, "create");
    a = work(s, 1);
    b = work(s, copy);
    EXPECT(n_waits(copy, b) == 1 && waits(copy, b, chan(1), a),
           "the copy waits for the stream's graphics work");
    b = work(s, copy);
    EXPECT(n_waits(copy, b) == 0, "the same channel needs no wait");
    retire(copy);
    a = work(s, 1);
    EXPECT(n_waits(1, a) == 0, "a passed point is not waited for");
    retire(1);
}

/* A wait submits nothing; the stream is not ready while it holds it; an event
 * recorded then carries it; the stream's next work waits for it. */
static void test_deferred_wait(void) {
    mc_stream_t *s1 = nullptr;
    mc_stream_t *s2 = nullptr;
    mc_event_t *ev = nullptr;
    mc_event_t *carried = nullptr;
    uint32_t before;
    uint32_t c;
    int k2;

    EXPECT(mc_stream_create(&ctx, &s1) == MC_OK && mc_stream_create(&ctx, &s2) == MC_OK, "create");
    EXPECT(mc_event_create(&ctx, &ev, 0) == MC_OK && mc_event_create(&ctx, &carried, 0) == MC_OK,
           "event create");
    (void)work(s1, 2);
    EXPECT(mc_event_record(&ctx, ev, s1) == MC_OK, "record");

    before = queued_total();
    EXPECT(mc_stream_wait_event(&ctx, s2, ev) == MC_OK, "wait");
    EXPECT(queued_total() == before && s2->gr == nullptr, "a wait submits nothing");
    EXPECT(mc_stream_query(&ctx, s2) == MC_ENOTREADY, "a stream holding a wait is not ready");
    /* A timed record submits the stream's waits with its timestamp (libcuda-research
     * stream/wait, lone-timed-after-wait), so the record, not the next work, waits. */
    EXPECT(mc_event_record(&ctx, carried, s2) == MC_OK && queued_total() == before + 1,
           "a timed record submits the wait and its timestamp");
    k2 = (int)(carried->at.ch - pool.ch);
    EXPECT(carried->n_waits == 0 && s2->n_owed == 0 &&
               waits(k2, carried->at.payload, chan(2), ev->at.payload),
           "the record waits for the event, and the event carries nothing");
    EXPECT(mc_event_query(&ctx, carried) == MC_ENOTREADY, "the record has not run");

    c = work(s2, 3);
    EXPECT(n_waits(3, c) == 0, "the next work does not wait again");
    retire(2);
    EXPECT(mc_event_query(&ctx, carried) == MC_ENOTREADY, "the record runs on its own channel");
    EXPECT(mc_stream_query(&ctx, s2) == MC_ENOTREADY, "s2's own work still runs");
    retire(3);
    EXPECT(mc_event_query(&ctx, carried) == MC_OK, "the record has run");
    EXPECT(mc_stream_query(&ctx, s2) == MC_OK, "and has run");
    EXPECT(mc_event_destroy(&ctx, ev) == MC_OK && mc_event_destroy(&ctx, carried) == MC_OK,
           "event destroy");
}

/* A ninth wait held: the eight before it are submitted, on the stream's
 * channel, and the ninth stays held. */
/* Stream memory operations' statuses, and that a valid one submits once. */
/* Event creation flags: DISABLE_TIMING's record submits nothing and its elapsed
 * time is INVALID_HANDLE, as libcuda (libcuda-research stream/event). */
static void test_event_flags(void) {
    mc_event_t *untimed = nullptr;
    mc_event_t *timed = nullptr;
    uint32_t before;
    float ms;

    EXPECT(mc_event_create(&ctx, &untimed, MC_EVENT_INTERPROCESS) == MC_EINVAL,
           "interprocess without disable-timing");
    EXPECT(mc_event_create(&ctx, &untimed, MC_EVENT_INTERPROCESS | MC_EVENT_DISABLE_TIMING) ==
               MC_EUNSUPPORTED,
           "interprocess");
    EXPECT(mc_event_create(&ctx, &untimed, 0x8) == MC_EINVAL, "an unknown flag");
    EXPECT(mc_event_create(&ctx, &untimed, MC_EVENT_DISABLE_TIMING | MC_EVENT_BLOCKING_SYNC) ==
               MC_OK,
           "disable timing");
    EXPECT(mc_event_create(&ctx, &timed, MC_EVENT_DEFAULT) == MC_OK, "default");
    before = queued_total();
    EXPECT(mc_event_record(&ctx, untimed, nullptr) == MC_OK, "untimed record");
    EXPECT(queued_total() == before, "an untimed record submits nothing");
    EXPECT(mc_event_record(&ctx, timed, nullptr) == MC_OK, "timed record");
    EXPECT(mc_event_elapsed_time(&ctx, &ms, untimed, timed) == MC_EHANDLE,
           "untimed has no elapsed");
    EXPECT(mc_event_destroy(&ctx, untimed) == MC_OK, "destroy untimed");
    EXPECT(mc_event_destroy(&ctx, timed) == MC_OK, "destroy timed");
}

static void test_memops(void) {
    /* A device block piece: its block sits at a VA-pool reservation below 2^40, and
     * its alias is preset to the same address (mc__alloc_alias returns a set alias
     * without the UVM map, which the unit test cannot make). */
    static mc_block_t test_block;
    static const NvU64 block_bytes = 2u << 20;
    void *cell;
    void *stale;
    mc_alloc_t *slot;
    EXPECT(mc__va_pool_init(MC_VA_POOL_BYTES(1)) == 0, "pool for the memops cell");
    cell = mc__va_pool_reserve(block_bytes, "test block");
    stale = mc__va_pool_reserve(4096, "unknown cell");
    EXPECT(cell != nullptr && (uintptr_t)cell < (1ULL << 40), "a block below 2^40");
    test_block.va = (NvU64)(uintptr_t)cell;
    test_block.size = block_bytes;
    ctx.blocks = &test_block;
    slot = mc__alloc_table_insert(&ctx);
    EXPECT(slot != nullptr, "the block's allocation");
    if (slot == nullptr) {
        return;
    }

    slot->ptr = cell;
    slot->kind = MC_ALLOC_DEVICE_BLOCK;
    slot->block = 0;
    slot->size = block_bytes;
    slot->alias = (NvU64)(uintptr_t)cell;
    mc_stream_batch_mem_op_t ops[2];

    memset(ops, 0, sizeof(ops));
    uint32_t before = queued_total();

    EXPECT(mc_stream_write_value32(&ctx, nullptr, cell, 1,
                                   MC_STREAM_WRITE_VALUE_NO_MEMORY_BARRIER) == MC_EINVAL,
           "write refuses NO_MEMORY_BARRIER");
    EXPECT(mc_stream_write_value64(&ctx, nullptr, cell, 1, 0x2) == MC_EINVAL, "write refuses 0x2");
    EXPECT(mc_stream_wait_value32(&ctx, nullptr, cell, 1, 0x4) == MC_EINVAL, "wait refuses 0x4");
    EXPECT(mc_stream_wait_value64(&ctx, nullptr, cell, 1, MC_STREAM_WAIT_VALUE_FLUSH) ==
               MC_EUNSUPPORTED,
           "wait refuses FLUSH without the feature");
    EXPECT(mc_stream_write_value32(&ctx, nullptr, nullptr, 1, 0) == MC_EINVAL, "null cell");
    /* Above 2^40 and not a block: no alias to reach it through, so refused. */
    EXPECT(mc_stream_write_value32(&ctx, nullptr, &timing_mem[16], 1, 0) == MC_EINVAL,
           "a cell above 2^40 with no block");
    EXPECT(queued_total() == before, "a refused op submits nothing");

    EXPECT(mc_stream_write_value32(&ctx, nullptr, cell, 1, MC_STREAM_WRITE_VALUE_DEFAULT) == MC_OK,
           "write");
    EXPECT(queued_total() == before + 1, "a write is one submission");
    EXPECT(mc_stream_wait_value64(&ctx, nullptr, cell, 1, MC_STREAM_WAIT_VALUE_NOR) == MC_OK,
           "wait NOR");

    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 0, nullptr, 0) == MC_OK, "an empty batch");
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, MC_STREAM_BATCH_MEM_OP_MAX + 1, ops, 0) ==
               MC_EINVAL,
           "a batch of 256");
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 1, ops, 1) == MC_EINVAL, "batch flags");
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 1, nullptr, 0) == MC_EINVAL, "batch without ops");
    ops[0].operation = 0;
    ops[0].addr = cell;
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 1, ops, 0) == MC_EINVAL, "unknown op type");
    ops[0].operation = MC_STREAM_MEM_OP_BARRIER;
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 1, ops, 0) == MC_OK, "barrier submits a MEMBAR");
    ops[0].operation = MC_STREAM_MEM_OP_FLUSH_REMOTE_WRITES;
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 1, ops, 0) == MC_EUNSUPPORTED,
           "flush remote writes");
    ops[0].operation = 8;
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 1, ops, 0) == MC_EINVAL, "atomic reduction (8)");
    ops[0].operation = MC_STREAM_MEM_OP_WRITE_VALUE_64;
    ops[0].value = 5;
    ops[0].flags = MC_STREAM_WRITE_VALUE_NO_MEMORY_BARRIER;
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 1, ops, 0) == MC_EINVAL, "batch write flag");
    ops[0].flags = MC_STREAM_WRITE_VALUE_DEFAULT;
    ops[1].operation = MC_STREAM_MEM_OP_WAIT_VALUE_32;
    ops[1].addr = cell;
    ops[1].value = 1;
    ops[1].flags = MC_STREAM_WAIT_VALUE_GEQ;
    before = queued_total();
    EXPECT(mc_stream_batch_mem_op(&ctx, nullptr, 2, ops, 0) == MC_OK, "a mixed batch");
    EXPECT(queued_total() == before + 1, "a batch is one submission");

    EXPECT(mc_stream_attach_mem_async(&ctx, nullptr, cell, 8, MC_STREAM_ATTACH_GLOBAL) == MC_EINVAL,
           "attach refuses non-managed memory");
    EXPECT(mc_stream_attach_mem_async(&ctx, nullptr, cell, 8, 0x8) == MC_EINVAL,
           "attach refuses an undefined flag");

    /* Managed memory attaches (libcuda, stream/wait); pageable host memory attaches where the
     * device has PAGEABLE_MEMORY_ACCESS, with length 4096 and 0 (libcuda, stream/memops). */
    {
        void *managed = mc__va_pool_reserve(4096, "test managed");
        mc_alloc_t *m = mc__alloc_table_insert(&ctx);
        EXPECT(managed != nullptr && m != nullptr, "a managed allocation");
        if (m != nullptr) {
            m->ptr = managed;
            m->kind = MC_ALLOC_MANAGED;
            m->size = 4096;
            EXPECT(mc_stream_attach_mem_async(&ctx, nullptr, managed, 4096,
                                              MC_STREAM_ATTACH_GLOBAL) == MC_OK,
                   "attach to managed memory");
            /* SINGLE on the NULL stream is refused, as libcuda's (stream/stream_claims,
             * cuStreamAttachMemAsync/null_single). */
            EXPECT(mc_stream_attach_mem_async(&ctx, nullptr, managed, 0, MC_STREAM_ATTACH_SINGLE) ==
                       MC_EINVAL,
                   "attach singly to the NULL stream");
            m->ptr = nullptr;
        }

        ctx.uvm_pageable = true;
        EXPECT(mc_stream_attach_mem_async(&ctx, nullptr, stale, 4096, MC_STREAM_ATTACH_GLOBAL) ==
                   MC_OK,
               "attach to pageable memory");
        EXPECT(mc_stream_attach_mem_async(&ctx, nullptr, stale, 0, MC_STREAM_ATTACH_GLOBAL) ==
                   MC_OK,
               "attach to pageable memory with length 0");
        ctx.uvm_pageable = false;
        EXPECT(mc_stream_attach_mem_async(&ctx, nullptr, stale, 4096, MC_STREAM_ATTACH_GLOBAL) ==
                   MC_EINVAL,
               "pageable memory without PAGEABLE_MEMORY_ACCESS is refused (not measured)");
        ctx.uvm_pageable = true;
    }

    /* Cells libcuda refuses (measured, stream/memops): a cell not in an allocation
     * (a freed or foreign address), a misaligned one, and a 64-bit op past the
     * block's end; a 32-bit op on the block's last word is inside it. */
    before = queued_total();
    EXPECT(mc_stream_write_value32(&ctx, nullptr, stale, 1, 0) == MC_EINVAL, "an unknown cell");
    EXPECT(mc_stream_write_value32(&ctx, nullptr, (char *)cell + 2, 1, 0) == MC_EINVAL,
           "a misaligned 32-bit cell");
    EXPECT(mc_stream_write_value64(&ctx, nullptr, (char *)cell + 4, 1, 0) == MC_EINVAL,
           "a misaligned 64-bit cell");
    EXPECT(mc_stream_write_value64(&ctx, nullptr, (char *)cell + block_bytes - 4, 1, 0) ==
               MC_EINVAL,
           "a 64-bit op past the block's end");
    EXPECT(mc_stream_write_value32(&ctx, nullptr, (char *)cell + block_bytes - 4, 1, 0) == MC_OK,
           "a 32-bit op on the block's last word");
    EXPECT(queued_total() == before + 1, "only the accepted op submits");
    slot->ptr = nullptr;
    EXPECT(mc_stream_write_value32(&ctx, nullptr, cell, 1, 0) == MC_EINVAL, "a freed cell");
    slot->ptr = cell;

    /* The special handles are not foreign: each op takes them like the NULL stream
     * (a handle read as a context would fault on 0x1 and 0x2). */
    before = queued_total();
    EXPECT(mc_stream_write_value32(&ctx, MC_STREAM_LEGACY, cell, 1, 0) == MC_OK, "write on legacy");
    EXPECT(mc_stream_write_value64(&ctx, MC_STREAM_PER_THREAD, cell, 1, 0) == MC_OK,
           "write64 on per-thread");
    EXPECT(mc_stream_wait_value32(&ctx, MC_STREAM_LEGACY, cell, 1, MC_STREAM_WAIT_VALUE_GEQ) ==
               MC_OK,
           "wait32 on legacy");
    EXPECT(mc_stream_wait_value64(&ctx, MC_STREAM_PER_THREAD, cell, 0, MC_STREAM_WAIT_VALUE_GEQ) ==
               MC_OK,
           "wait64 on per-thread");
    ops[0].operation = MC_STREAM_MEM_OP_WRITE_VALUE_32;
    ops[0].addr = cell;
    ops[0].value = 1;
    ops[0].flags = MC_STREAM_WRITE_VALUE_DEFAULT;
    EXPECT(mc_stream_batch_mem_op(&ctx, MC_STREAM_LEGACY, 1, ops, 0) == MC_OK, "batch on legacy");
    EXPECT(mc_stream_batch_mem_op(&ctx, MC_STREAM_PER_THREAD, 1, ops, 0) == MC_OK,
           "batch on per-thread");
    EXPECT(mc_stream_attach_mem_async(&ctx, MC_STREAM_LEGACY, cell, 8, MC_STREAM_ATTACH_GLOBAL) ==
               MC_EINVAL,
           "attach on legacy refuses non-managed memory");
    EXPECT(queued_total() == before + 6, "each special-handle op is one submission");
}

/* A destroyed blocking stream with work pending stays a NULL-stream peer until that work
 * retires (libcuda's NULL work waits for it: probes/stream/destroy_order); a retired one is
 * freed by the next destroy. */
static void test_destroyed_order(void) {
    mc_stream_t *b = nullptr;
    uint32_t pb;
    uint32_t pd;

    EXPECT(mc_stream_create(&ctx, &b) == MC_OK, "create");
    pb = work(b, 1);
    EXPECT(mc_stream_destroy(&ctx, b) == MC_OK, "destroy with work pending");
    EXPECT(mc_stream_destroy(&ctx, b) == MC_EINVAL, "a destroyed stream is refused");
    pd = work(&default_stream, 3);
    EXPECT(waits(3, pd, chan(1), pb), "NULL waits for a destroyed blocking stream's pending work");

    for (int k = 0; k < CHANNELS; k++) {
        retire(k);
    }

    EXPECT(mc_stream_create(&ctx, &b) == MC_OK && mc_stream_destroy(&ctx, b) == MC_OK,
           "a destroy sweeps the retired one");
    {
        bool linked = false;
        for (mc_stream_t *s = ctx.streams; s != nullptr; s = s->next) {
            linked = linked || s == b;
        }

        EXPECT(!linked, "a retired destroyed stream is unlinked");
    }

    for (int k = 0; k < CHANNELS; k++) {
        retire(k);
    }
}

/* A NULL output pointer is MC_EINVAL for each query (libcuda's answer, research
 * priority_clamp null_*_out, one per process: not in any baseline). */
static void test_null_outputs(void) {
    mc_stream_t *b = nullptr;
    EXPECT(mc_stream_create(&ctx, &b) == MC_OK, "create");
    EXPECT(mc_stream_get_flags(&ctx, b, nullptr) == MC_EINVAL, "flags to a NULL output");
    EXPECT(mc_stream_get_priority(&ctx, b, nullptr) == MC_EINVAL, "priority to a NULL output");
    EXPECT(mc_stream_get_device(&ctx, b, nullptr) == MC_EINVAL, "device to a NULL output");
    EXPECT(mc_stream_get_id(&ctx, b, nullptr) == MC_EINVAL, "id to a NULL output");
    EXPECT(mc_stream_destroy(&ctx, b) == MC_OK, "destroy");
}

/* A NULL, legacy or per-thread stream with no context is MC_ECONTEXT, as libcuda's INVALID_CONTEXT
 * with no current context (libcuda-research stream/null_handles); a live stream names its own
 * context; NULL handles are MC_EHANDLE where libcuda says INVALID_HANDLE. */
static void test_null_handles(void) {
    mc_stream_t *b = nullptr;
    mc_event_t *e = nullptr;
    unsigned int flags = 9;

    EXPECT(mc_stream_wait_event(nullptr, nullptr, nullptr) == MC_ECONTEXT,
           "wait, NULL stream, no ctx");
    EXPECT(mc_stream_get_flags(nullptr, nullptr, &flags) == MC_ECONTEXT,
           "flags, NULL stream, no ctx");
    EXPECT(mc_stream_get_flags(nullptr, MC_STREAM_LEGACY, &flags) == MC_ECONTEXT,
           "flags, legacy stream, no ctx");
    EXPECT(mc_stream_query(nullptr, MC_STREAM_PER_THREAD) == MC_ECONTEXT,
           "query, per-thread stream, no ctx");
    EXPECT(mc_event_record(nullptr, nullptr, nullptr) == MC_ECONTEXT,
           "record, NULL stream, no ctx");
    EXPECT(mc_event_record_with_flags(nullptr, nullptr, nullptr, 0) == MC_ECONTEXT,
           "record with flags, NULL stream, no ctx");
    EXPECT(mc_stream_create(nullptr, &b) == MC_ECONTEXT, "create, no ctx");

    /* NULL handles: destroy before the state, the special streams after it. */
    EXPECT(mc_stream_destroy(nullptr, nullptr) == MC_EHANDLE, "destroy NULL, no ctx");
    EXPECT(mc_stream_destroy(&ctx, nullptr) == MC_EHANDLE, "destroy NULL");
    EXPECT(mc_stream_destroy(&ctx, MC_STREAM_LEGACY) == MC_EHANDLE, "destroy legacy");
    EXPECT(mc_stream_destroy(&ctx, MC_STREAM_PER_THREAD) == MC_EHANDLE, "destroy per-thread");
    EXPECT(mc_stream_destroy(nullptr, MC_STREAM_LEGACY) == MC_ECONTEXT, "destroy legacy, no ctx");
    EXPECT(mc_event_destroy(nullptr, nullptr) == MC_EHANDLE, "event destroy NULL, no ctx");
    EXPECT(mc_event_query(&ctx, nullptr) == MC_EHANDLE, "event query NULL");
    EXPECT(mc_event_synchronize(&ctx, nullptr) == MC_EHANDLE, "event synchronize NULL");
    EXPECT(mc_event_record(&ctx, nullptr, nullptr) == MC_EHANDLE, "record a NULL event");
    EXPECT(mc_stream_wait_event(&ctx, nullptr, nullptr) == MC_EHANDLE, "wait on a NULL event");

    /* A live stream or event with no context takes its own. */
    EXPECT(mc_stream_create(&ctx, &b) == MC_OK, "create");
    EXPECT(mc_event_create(&ctx, &e, MC_EVENT_DISABLE_TIMING) == MC_OK, "event create");
    EXPECT(mc_stream_get_flags(nullptr, b, &flags) == MC_OK && flags == 0,
           "flags of a live stream, no ctx");
    EXPECT(mc_event_record(nullptr, e, b) == MC_OK, "record on a live stream, no ctx");
    EXPECT(mc_event_query(nullptr, e) == MC_OK || mc_event_query(nullptr, e) == MC_ENOTREADY,
           "query a live event, no ctx");
    EXPECT(mc_stream_copy_attributes(nullptr, nullptr, b) == MC_ECONTEXT,
           "copy attributes to the NULL stream, no ctx");
    EXPECT(mc_stream_copy_attributes(nullptr, b, nullptr) == MC_ECONTEXT,
           "copy attributes from the NULL stream, no ctx");
    EXPECT(mc_stream_copy_attributes(nullptr, b, b) == MC_OK, "copy attributes, live, no ctx");
    EXPECT(mc_event_destroy(nullptr, e) == MC_OK, "event destroy, no ctx");
    EXPECT(mc_stream_destroy(nullptr, b) == MC_OK, "destroy a live stream, no ctx");
}

/* The timing block's slots: 4096 events at most, a destroyed event's slot held
 * until its record retires, and elapsed time from the timestamps. */
static void test_timing(void) {
    static mc_event_t *evs[4096];
    mc_event_t *a = nullptr;
    mc_event_t *b = nullptr;
    float ms = -1.0f;

    for (int i = 0; i < 4096; i++) {
        EXPECT(mc_event_create(&ctx, &evs[i], 0) == MC_OK, "event %d", i);
    }

    EXPECT(mc_event_create(&ctx, &a, 0) == MC_EALLOC, "the block is full");
    EXPECT(mc_event_record(&ctx, evs[0], nullptr) == MC_OK, "record");
    EXPECT(mc_event_destroy(&ctx, evs[0]) == MC_OK, "destroy a pending record");
    EXPECT(mc_event_create(&ctx, &a, 0) == MC_EALLOC, "a pending record holds its slot");
    retire(0);
    EXPECT(mc_event_create(&ctx, &a, 0) == MC_OK, "a retired record frees its slot");

    EXPECT(mc_event_create(&ctx, &b, 0) == MC_EALLOC, "full again");
    EXPECT(mc_event_destroy(&ctx, a) == MC_OK, "destroy a");
    EXPECT(mc_event_create(&ctx, &b, 0) == MC_OK, "a never-recorded slot is free at once");
    EXPECT(mc_event_destroy(&ctx, b) == MC_OK, "destroy b");
    for (int i = 1; i < 4096; i++) {
        EXPECT(mc_event_destroy(&ctx, evs[i]) == MC_OK, "destroy %d", i);
    }

    /* Elapsed time: two events recorded on the default stream, read once both have passed. */
    EXPECT(mc_event_create(&ctx, &a, 0) == MC_OK && mc_event_create(&ctx, &b, 0) == MC_OK, "pair");
    EXPECT(mc_event_elapsed_time(&ctx, &ms, a, b) == MC_EHANDLE, "unrecorded");
    EXPECT(mc_event_record(&ctx, a, nullptr) == MC_OK && mc_event_record(&ctx, b, nullptr) == MC_OK,
           "record the pair");
    EXPECT(mc_event_elapsed_time(&ctx, nullptr, a, b) == MC_EINVAL, "null output");
    EXPECT(mc_event_elapsed_time(&ctx, &ms, nullptr, b) == MC_EHANDLE, "null start");
    EXPECT(mc_event_elapsed_time(&ctx, &ms, a, b) == MC_ENOTREADY, "not yet run");
    retire(0);
    *(volatile uint64_t *)(uintptr_t)(a->ts + 8) = 1000;
    *(volatile uint64_t *)(uintptr_t)(b->ts + 8) = 3501000;
    EXPECT(mc_event_elapsed_time(&ctx, &ms, a, b) == MC_OK, "elapsed");
    EXPECT(ms > 3.4999f && ms < 3.5001f, "3.5 ms from 3.5 ms of nanoseconds (got %f)", ms);
    /* An end recorded before the start is a negative time: the signed difference. */
    EXPECT(mc_event_elapsed_time(&ctx, &ms, b, a) == MC_OK, "elapsed, end before start");
    EXPECT(ms < -3.4999f && ms > -3.5001f, "-3.5 ms, end before start (got %f)", ms);
    EXPECT(mc_event_destroy(&ctx, a) == MC_OK && mc_event_destroy(&ctx, b) == MC_OK,
           "destroy pair");
}

/* A NULL source copies nothing and succeeds (libcuda's null_src); a stream's own
 * attributes are its own. */
static void test_copy_attributes(void) {
    mc_stream_t *s1 = nullptr;
    mc_stream_t *s2 = nullptr;
    mc_stream_attr_value_t value;
    mc_stream_attr_value_t got;

    EXPECT(mc_stream_create(&ctx, &s1) == MC_OK && mc_stream_create(&ctx, &s2) == MC_OK, "streams");
    memset(&value, 0, sizeof(value));
    value.sync_policy = 1;
    EXPECT(mc_stream_set_attribute(&ctx, s1, MC_STREAM_ATTR_SYNC_POLICY, &value) == MC_OK,
           "set on s1");
    EXPECT(mc_stream_copy_attributes(&ctx, s1, nullptr) == MC_OK, "a NULL source is MC_OK");
    EXPECT(mc_stream_get_attribute(&ctx, s1, MC_STREAM_ATTR_SYNC_POLICY, &got) == MC_OK &&
               got.sync_policy == 1,
           "a NULL source changes nothing");
    EXPECT(mc_stream_copy_attributes(&ctx, s2, s1) == MC_OK, "copy from s1");
    EXPECT(mc_stream_get_attribute(&ctx, s2, MC_STREAM_ATTR_SYNC_POLICY, &got) == MC_OK &&
               got.sync_policy == 1,
           "the copy carries the attribute");
}

/* Create events until the timing block is full; the count given. */
static int fill_events(mc_event_t **out, int max) {
    int n = 0;

    while (n < max && mc_event_create(&ctx, &out[n], 0) == MC_OK) {
        n++;
    }

    return n;
}

static void drain_events(mc_event_t **out, int n) {
    for (int i = 0; i < n; i++) {
        EXPECT(mc_event_destroy(&ctx, out[i]) == MC_OK, "drain %d", i);
    }
}

/* A timed event recorded on two channels (the second record replaces the first point)
 * and destroyed: its slot is held until both records retire, not only the last. */
static void test_timing_older(void) {
    static mc_event_t *outs[4096];
    mc_stream_t *s1 = nullptr;
    mc_stream_t *s2 = nullptr;
    mc_event_t *e = nullptr;
    int free0;
    int held;

    EXPECT(mc_stream_create(&ctx, &s1) == MC_OK && mc_stream_create(&ctx, &s2) == MC_OK, "streams");
    free0 = fill_events(outs, 4096);
    drain_events(outs, free0);

    (void)work(s1, 0);
    (void)work(s2, 2);
    EXPECT(mc_event_create(&ctx, &e, 0) == MC_OK, "event");
    EXPECT(mc_event_record(&ctx, e, s1) == MC_OK, "record on channel 0");
    EXPECT(mc_event_record(&ctx, e, s2) == MC_OK, "record on channel 2");
    EXPECT(mc_event_destroy(&ctx, e) == MC_OK, "destroy with two records pending");

    held = fill_events(outs, 4096);
    EXPECT(held == free0 - 1, "the slot is held while records are pending (%d of %d)", held, free0);
    drain_events(outs, held);

    /* The later record retires first: the earlier one, on channel 0, still writes the slot. */
    retire(2);
    held = fill_events(outs, 4096);
    EXPECT(held == free0 - 1, "still held: channel 0's record is pending (%d of %d)", held, free0);
    drain_events(outs, held);

    retire(0);
    held = fill_events(outs, 4096);
    EXPECT(held == free0, "the slot is reused once both records retired (%d of %d)", held, free0);
    drain_events(outs, held);
}

static void retire_all(void) {
    for (int k = 0; k < CHANNELS; k++) {
        retire(k);
    }
}

/* The blocking order: NULL waits for a blocking stream's pending work and the reverse, a
 * non-blocking stream and two blocking streams wait for nothing, a pending point that has
 * passed is not waited for; the per-thread stream is the NULL stream's peer as a blocking one is.
 */
static void test_blocking_order(void) {
    mc_stream_t *b = nullptr;
    mc_stream_t *nb = nullptr;
    mc_stream_t *b2 = nullptr;
    mc_stream_t *pt = nullptr;
    uint32_t pb;
    uint32_t pn;
    uint32_t pd;
    uint32_t p2;
    uint32_t x;
    uint32_t y;
    uint32_t px;
    uint64_t id_pt = 0;
    uint64_t id_null = 0;
    uint64_t id_leg = 0;

    EXPECT(mc_stream_create(&ctx, &b) == MC_OK && mc_stream_create(&ctx, &b2) == MC_OK &&
               mc_stream_create_with_priority(&ctx, MC_STREAM_NON_BLOCKING, 0, &nb) == MC_OK,
           "create");
    EXPECT(b->flags == 0 && nb->flags == MC_STREAM_NON_BLOCKING, "a blocking create is flags 0");

    pb = work(b, 1);
    pn = work(nb, 2);
    pd = work(&default_stream, 3);
    EXPECT(waits(3, pd, chan(1), pb), "NULL waits for a blocking stream's pending work");
    EXPECT(n_waits(3, pd) == 1 && !waits(3, pd, chan(2), pn),
           "NULL does not wait for a non-blocking stream");

    p2 = work(b2, 5);
    x = work(b, 6);
    EXPECT(waits(6, x, chan(3), pd), "a blocking stream waits for the NULL stream's pending work");
    EXPECT(!waits(6, x, chan(5), p2), "two blocking streams are not ordered");
    EXPECT(!waits(6, x, chan(2), pn), "a blocking stream is not ordered with a non-blocking one");

    retire(3);
    y = work(b, 7);
    EXPECT(!waits(7, y, chan(3), pd), "an acquire for passed NULL work is elided");

    pd = work(&default_stream, 8);
    EXPECT(waits(8, pd, chan(5), p2) && waits(8, pd, chan(7), y) && n_waits(8, pd) == 2,
           "NULL waits for every pending blocking stream, and no more");
    retire_all();

    /* Legacy is the NULL stream, and the per-thread stream one stream per context and thread. */
    EXPECT(mc__stream_resolve(&ctx, MC_STREAM_LEGACY) == &default_stream, "legacy is NULL");
    EXPECT(mc_stream_get_id(&ctx, MC_STREAM_LEGACY, &id_leg) == MC_OK &&
               mc_stream_get_id(&ctx, nullptr, &id_null) == MC_OK && id_leg == id_null,
           "legacy has the NULL stream's id");

    pt = mc__stream_resolve(&ctx, MC_STREAM_PER_THREAD);
    EXPECT(pt != nullptr && pt != &default_stream && pt->per_thread && pt->flags == 0,
           "a per-thread stream, flags 0");
    EXPECT(mc__stream_resolve(&ctx, MC_STREAM_PER_THREAD) == pt, "the same stream again");
    EXPECT(mc_stream_get_id(&ctx, MC_STREAM_PER_THREAD, &id_pt) == MC_OK && id_pt != id_null,
           "its own id");

    px = work(pt, 9);
    pd = work(&default_stream, 10);
    EXPECT(waits(10, pd, chan(9), px), "NULL waits for the per-thread stream's pending work");
    x = work(b, 11);
    EXPECT(!waits(11, x, chan(9), px), "a blocking stream does not wait for a per-thread stream");
    retire_all();

    /* A context's serial keys its per-thread stream: another context gets its own. */
    ctx.serial = ++serial_seq;
    EXPECT(mc__stream_resolve(&ctx, MC_STREAM_PER_THREAD) != pt, "a new context, a new stream");
    retire_all();
}

/* More pending peers than the eight owed waits: a join submission on the NULL stream takes the
 * first eight, and the stream's submission takes the rest (libcuda-research stream/pool_map). */
static void test_order_join(void) {
    mc_stream_t *st[12];
    uint32_t at[12];
    uint32_t joined;

    /* The NULL stream's last point on channel 0, retired, so the join goes there too. */
    (void)work(&default_stream, 0);
    retire_all();
    for (int i = 0; i < 12; i++) {
        EXPECT(mc_stream_create(&ctx, &st[i]) == MC_OK, "create %d", i);
        at[i] = work(st[i], i + 1);
    }

    joined = work(&default_stream, 0);
    EXPECT(n_waits(0, joined - 1) == 8 && n_waits(0, joined) == 4,
           "a join of eight, then four (got %u and %u)", n_waits(0, joined - 1),
           n_waits(0, joined));
    for (int k = 1; k <= 12; k++) {
        EXPECT(waits(0, joined - 1, chan(k), at[k - 1]) || waits(0, joined, chan(k), at[k - 1]),
               "the NULL stream's next work follows blocking stream %d", k);
    }

    EXPECT(default_stream.n_owed == 0, "the owed waits are all submitted");
    retire_all();
}

static void test_owed_overflow(void) {
    mc_stream_t *s = nullptr;
    mc_stream_t *w = nullptr;
    mc_event_t ev[9];
    uint32_t at[9];
    uint32_t before;
    uint32_t p;

    EXPECT(mc_stream_create(&ctx, &s) == MC_OK && mc_stream_create(&ctx, &w) == MC_OK, "create");
    for (int i = 0; i < 9; i++) {
        at[i] = work(w, 4 + i);
        ev[i] = (mc_event_t){.ctx = &ctx, .at = {chan(4 + i), at[i]}};
    }

    for (int i = 0; i < 8; i++) {
        EXPECT(mc_stream_wait_event(&ctx, s, &ev[i]) == MC_OK, "wait %d", i);
    }

    before = queued_total();
    EXPECT(s->n_owed == 8 && s->gr == nullptr, "eight waits held, nothing submitted");
    EXPECT(mc_stream_wait_event(&ctx, s, &ev[8]) == MC_OK, "ninth wait");
    EXPECT(queued_total() == before + 1 && s->gr != nullptr, "the eight went in one submission");
    p = s->last.payload;
    for (int i = 0; i < 8; i++) {
        EXPECT(waits((int)(s->gr - pool.ch), p, chan(4 + i), at[i]), "it waits for event %d", i);
    }

    EXPECT(s->n_owed == 1 && s->owed[0].ch == chan(12) && s->owed[0].payload == at[8],
           "the ninth stays held");
    for (int k = 0; k < CHANNELS; k++) {
        retire(k);
    }
}

int main(void) {
    size_t n = 0;
    const mc_arch_desc_t *const *all = mc__arch_registry(&n);

    mc__process_ready(); /* the contexts below are built by hand */

    for (size_t i = 0; i < n; i++) {
        setup(all[i]);
        test_blocking_order();
        test_destroyed_order();
        test_null_outputs();
        test_null_handles();
        test_order_join();
        test_cross_channel();
        test_deferred_wait();
        test_owed_overflow();
        test_memops();
        test_timing();
        test_timing_older();
        test_copy_attributes();
        test_event_flags();
        teardown();
    }

    if (failures != 0) {
        printf("%d stream ordering check(s) failed\n", failures);
        return 1;
    }

    printf("PASS: stream ordering on %zu backend(s)\n", n);
    return 0;
}
