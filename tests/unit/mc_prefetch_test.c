/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_prefetch_test — mc_mem_prefetch and the batch calls order their UVM
 * calls as libcuda did on an A2 (probes/memory/mem_prefetch, mem_batch): at
 * once on an idle stream, from the worker once a busy stream's earlier work
 * retires, with the stream's cell and payload on the last migration; a
 * refused migration does not hold the stream; a discard waits for the
 * stream's prefetches, and an event for those before it.  No GPU: the
 * stream's channel semaphore is a variable the test moves, and UVM and the
 * pool are fakes.
 */
#define _GNU_SOURCE /* getcpu, to check the node passed for the host */

#include "channel/channel.h"
#include "context/context.h"
#include "gpu/process.h"
#include "hal/arch.h"
#include "memory/alloc.h"
#include "memory/block.h"
#include "stream/prefetch.h"
#include "stream/stream.h"
#include "stream/timing.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <nvCpuUuid.h>
#include <nverror.h>
#include <nvstatus.h>
#include <uvm_types.h>

#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define MANAGED 0x732660000000ULL

static uint32_t pool[64]; /* the fake semaphore pool */
static volatile uint32_t gpu_sema;

/* The migrations made, and by which thread. */
static struct {
    int calls;
    NvU64 base;
    NvU64 length;
    NvU8 uuid[NV_UUID_LEN];
    NvS32 node;
    NvU64 semaphore;
    NvU32 payload;
    pthread_t thread;
} last;

/* Every UVM call, in order, from the batch tests on. */
static struct {
    char kind; /* 'm' migrate, 'd' discard */
    NvU64 base;
    NvU64 length;
    NvU64 flags;
    NvU8 uuid0;
    NvS32 node;
    NvU64 semaphore;
    NvU32 payload;
} log_[16];

static int log_len;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int pool_frees;

static void log_call(char kind, NvU64 base, NvU64 length, NvU64 flags, const NvU8 *uuid, NvS32 node,
                     NvU64 semaphore, NvU32 payload) {
    if (log_len < 16) {
        log_[log_len++] = (typeof(log_[0])){kind, base,      length, flags, uuid ? uuid[0] : 0,
                                            node, semaphore, payload};
    }
}

NV_STATUS __wrap_mc__uvm_migrate(int uvm_fd, NvU64 base, NvU64 length, const NvU8 uuid[NV_UUID_LEN],
                                 NvS32 cpu_numa_node, NvU64 semaphore, NvU32 payload);
NV_STATUS __wrap_mc__uvm_discard(int uvm_fd, NvU64 base, NvU64 length, NvU64 flags);
void *__wrap_mc__va_pool_reserve(NvU64 size, const char *label);
void __wrap_mc__va_pool_unmap(void *ptr, NvU64 size);
NV_STATUS __wrap_mc__uvm_alloc_semaphore_pool(int uvm_fd, NvU64 base, NvU64 length,
                                              const NvU8 inst_uuid[NV_UUID_LEN]);
bool __wrap_mc__va_window_back(NvU64 va, NvU64 size, int fd);
NV_STATUS __wrap_mc__uvm_validate_va_range(int uvm_fd, NvU64 base, NvU64 length);
NV_STATUS __wrap_mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label);

NV_STATUS __wrap_mc__uvm_migrate(int uvm_fd, NvU64 base, NvU64 length, const NvU8 uuid[NV_UUID_LEN],
                                 NvS32 cpu_numa_node, NvU64 semaphore, NvU32 payload) {
    (void)uvm_fd;
    pthread_mutex_lock(&lock);
    last.calls++;
    last.base = base;
    last.length = length;
    memcpy(last.uuid, uuid, NV_UUID_LEN);
    last.node = cpu_numa_node;
    last.semaphore = semaphore;
    last.payload = payload;
    last.thread = pthread_self();
    log_call('m', base, length, 0, uuid, cpu_numa_node, semaphore, payload);
    pthread_mutex_unlock(&lock);
    return base < MANAGED ? NV_ERR_INVALID_ADDRESS : NV_OK;
}

NV_STATUS __wrap_mc__uvm_discard(int uvm_fd, NvU64 base, NvU64 length, NvU64 flags) {
    (void)uvm_fd;
    pthread_mutex_lock(&lock);
    log_call('d', base, length, flags, nullptr, 0, 0, 0);
    pthread_mutex_unlock(&lock);
    return NV_OK;
}

/* The semaphore pool: 2 MiB of libmc's VA pool, which the fake backs with
 * host memory the test reads. */
void *__wrap_mc__va_pool_reserve(NvU64 size, const char *label) {
    (void)label;
    EXPECT(size == 2u << 20);
    return pool;
}

void __wrap_mc__va_pool_unmap(void *ptr, NvU64 size) {
    EXPECT(ptr == pool && size == 2u << 20);
}

NV_STATUS __wrap_mc__uvm_alloc_semaphore_pool(int uvm_fd, NvU64 base, NvU64 length,
                                              const NvU8 inst_uuid[NV_UUID_LEN]) {
    (void)uvm_fd;
    (void)inst_uuid;
    EXPECT(base == (NvU64)(uintptr_t)pool && length == 2u << 20);
    return NV_OK;
}

bool __wrap_mc__va_window_back(NvU64 va, NvU64 size, int fd) {
    (void)fd;
    EXPECT(va == (NvU64)(uintptr_t)pool && size == 2u << 20);
    return true;
}

NV_STATUS __wrap_mc__uvm_validate_va_range(int uvm_fd, NvU64 base, NvU64 length) {
    (void)uvm_fd;
    (void)base;
    (void)length;
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label) {
    (void)uvm_fd;
    (void)label;
    EXPECT(base == (NvU64)(uintptr_t)pool);
    pool_frees++;
    return NV_OK;
}

static int calls(void) {
    int n;

    pthread_mutex_lock(&lock);
    n = last.calls;
    pthread_mutex_unlock(&lock);
    return n;
}

/* Wait up to a second for the migration count to reach `n`. */
static bool calls_reach(int n) {
    struct timespec t = {.tv_nsec = 1000000};

    for (int i = 0; i < 1000 && calls() < n; i++) {
        nanosleep(&t, nullptr);
    }

    return calls() >= n;
}

static int logged(void) {
    int n;

    pthread_mutex_lock(&lock);
    n = log_len;
    pthread_mutex_unlock(&lock);
    return n;
}

/* Wait up to a second for `n` calls logged. */
static bool log_reach(int n) {
    struct timespec t = {.tv_nsec = 1000000};

    for (int i = 0; i < 1000 && logged() < n; i++) {
        nanosleep(&t, nullptr);
    }

    return logged() >= n;
}

static mc_channel_t ce;
static mc_stream_t stream;
static uint64_t timing_mem[8192]; /* 64 KiB: the slots of the host timing block */

/* The default stream's channel's host memory: its ring, USERD and notifier. */
static struct {
    NvNotification notifier;
    uint32_t userd[128];
    uint32_t gpfifo[MC_GPFIFO_ENTRIES * 2];
    uint32_t pb[MC_PB_SIZE / sizeof(uint32_t)];
} ce_mem;

static mc_ctx_t *make_ctx(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    mc_alloc_t *s;

    memset(ctx->gpu_inst_uuid, 0x76, NV_UUID_LEN);
    ctx->blocks = calloc(2, sizeof(*ctx->blocks));
    ctx->blocks[0] = (mc_block_t){.va = MANAGED,
                                  .size = 2u << 20,
                                  .kind = MC_BLOCK_MANAGED,
                                  .hints = calloc(512, sizeof(mc_page_hint_t))};
    ctx->blocks[1] = (mc_block_t){.va = 0x10008000000ULL, .size = 2u << 20};
    ctx->block_len = ctx->block_cap = 2;
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)MANAGED,
                      .gpu_va = MANAGED,
                      .size = 1u << 20,
                      .requested = 1u << 20,
                      .kind = MC_ALLOC_MANAGED,
                      .block = 0};
    s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)0x10008000000ULL,
                      .gpu_va = 0x10008000000ULL,
                      .size = 4096,
                      .requested = 4096,
                      .kind = MC_ALLOC_DEVICE_BLOCK,
                      .block = 1};

    /* The stream's channel takes submissions (an event's record), so it has a ring. */
    ce.arch = &mc_arch_hopper;
    ce.h_channel = 0xc000;
    ce.sema_ptr = &gpu_sema;
    ce.error_notifier = &ce_mem.notifier;
    ce.userd_cpu = ce_mem.userd;
    ce.gpfifo_ring = ce_mem.gpfifo;
    ce.gpfifo_entries = MC_GPFIFO_ENTRIES;
    ce.pb_cpu = ce_mem.pb;
    ce.pb_gpu_va = 0x200000000ULL;
    stream = (mc_stream_t){.ctx = ctx, .gr = &ce};
    ctx->default_stream = &stream;
    mc__timing_attach_host(ctx, timing_mem);
    return ctx;
}

static mc_status_t prefetch(mc_ctx_t *ctx, uint64_t p, size_t n, mc_mem_location_type_t type,
                            int id) {
    mc_mem_location_t loc = {type, id};

    return mc_mem_prefetch(ctx, (void *)p, n, loc, nullptr);
}

static int attr(mc_ctx_t *ctx, mc_mem_range_attr_t a) {
    int v = 0x5a5a5a5a;

    EXPECT(mc_mem_range_get_attribute(ctx, &v, sizeof(v), a, (void *)MANAGED, 4096) == MC_OK);
    return v;
}

static void test_idle(mc_ctx_t *ctx) {
    gpu_sema = 5;
    ce.sema_payload = 5;
    stream.last = (mc_point_t){&ce, 5};
    EXPECT(prefetch(ctx, MANAGED + 100, 1000, MC_MEM_LOCATION_TYPE_DEVICE, 0) == MC_OK);
    EXPECT(calls() == 1 && pthread_equal(last.thread, pthread_self()));
    EXPECT(last.base == MANAGED && last.length == 0x1000);
    EXPECT(memcmp(last.uuid, ctx->gpu_inst_uuid, NV_UUID_LEN) == 0 && last.node == 0);
    EXPECT(last.semaphore == (NvU64)(uintptr_t)&pool[0] && last.payload == 1);
    EXPECT(attr(ctx, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION) == 0);
    EXPECT(attr(ctx, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE) == 1);

    /* The stream is done once UVM writes the payload. */
    EXPECT(mc__prefetch_query(&stream) == MC_ENOTREADY);
    pool[0] = 1;
    EXPECT(mc__prefetch_query(&stream) == MC_OK);
}

static void test_busy(mc_ctx_t *ctx) {
    struct timespec t = {.tv_nsec = 20000000};
    unsigned cpu = 0;
    unsigned node = 0;

    /* The copy before it has not retired: the call returns, nothing is made. */
    ce.sema_payload = 7;
    stream.last = (mc_point_t){&ce, 7};
    EXPECT(prefetch(ctx, MANAGED, 4096, MC_MEM_LOCATION_TYPE_HOST, 0) == MC_OK);
    nanosleep(&t, nullptr);
    EXPECT(calls() == 1);
    EXPECT(mc__prefetch_query(&stream) == MC_ENOTREADY);
    EXPECT(attr(ctx, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION) == -1);
    EXPECT(attr(ctx, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_ID) == -1);

    /* A second one queues behind it, though nothing else is outstanding. */
    EXPECT(prefetch(ctx, MANAGED, 4096, MC_MEM_LOCATION_TYPE_HOST_NUMA, 3) == MC_OK);
    EXPECT(calls() == 1);

    /* The copy retires: the worker makes the first, and the second once the
     * first has migrated. */
    gpu_sema = 7;
    EXPECT(calls_reach(2));
    nanosleep(&t, nullptr);
    EXPECT(calls() == 2 && last.payload == 2);
    pool[0] = 2;
    EXPECT(calls_reach(3));
    EXPECT(!pthread_equal(last.thread, pthread_self()));
    EXPECT(last.payload == 3 && last.node == 3);
    EXPECT(memcmp(last.uuid, NV_PROCESSOR_UUID_CPU_DEFAULT.uuid, NV_UUID_LEN) == 0);
    EXPECT(attr(ctx, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE) == 3);
    EXPECT(attr(ctx, MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_ID) == 3);
    pool[0] = 3;

    /* The host is the calling thread's node. */
    EXPECT(prefetch(ctx, MANAGED, 4096, MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT, 0) == MC_OK);
    EXPECT(calls() == 4 && getcpu(&cpu, &node) == 0 && last.node == (NvS32)node);

    /* A prefetch still migrating is outstanding work, though the channel is
     * idle: the next returns at once and the worker makes it once the first
     * has landed, so the cell never has two releases in flight (libcuda,
     * mem_prefetch_race). */
    EXPECT(prefetch(ctx, MANAGED, 4096, MC_MEM_LOCATION_TYPE_DEVICE, 0) == MC_OK);
    nanosleep(&t, nullptr);
    EXPECT(calls() == 4);
    pool[0] = 4;
    EXPECT(calls_reach(5) && last.payload == 5 && !pthread_equal(last.thread, pthread_self()));
    pool[0] = 5;
}

static void test_refused(mc_ctx_t *ctx) {
    int before = calls();

    EXPECT(prefetch(ctx, MANAGED, 4096, MC_MEM_LOCATION_TYPE_DEVICE, 7) == MC_EDEVICE);
    {
        const void *p = (const void *)MANAGED;
        size_t n = 4096;
        size_t start = 0;
        mc_mem_location_t seven = {MC_MEM_LOCATION_TYPE_DEVICE, 7};

        /* libcuda's batch refuses another device as an invalid value. */
        EXPECT(mc_mem_prefetch_batch(ctx, &p, &n, 1, &seven, &start, 1, 0, &stream) == MC_EINVAL);
    }

    EXPECT(prefetch(ctx, MANAGED, 4096, MC_MEM_LOCATION_TYPE_INVALID, 0) == MC_EINVAL);
    EXPECT(prefetch(ctx, MANAGED, 0, MC_MEM_LOCATION_TYPE_DEVICE, 0) == MC_EINVAL);
    EXPECT(prefetch(ctx, MANAGED, (1u << 20) + 1, MC_MEM_LOCATION_TYPE_DEVICE, 0) == MC_EINVAL);
    EXPECT(prefetch(ctx, 0x10008000000ULL, 4096, MC_MEM_LOCATION_TYPE_DEVICE, 0) == MC_EINVAL);
    EXPECT(calls() == before);

    /* UVM refuses an unknown pointer: not an error, and the stream does not
     * wait for it. */
    EXPECT(prefetch(ctx, 0x1000, 4096, MC_MEM_LOCATION_TYPE_DEVICE, 0) == MC_OK);
    EXPECT(calls() == before + 1 && last.base == 0x1000);
    EXPECT(mc__prefetch_query(&stream) == MC_OK);
}

#define M(off) ((const void *)(uintptr_t)(MANAGED + (off)))

static const mc_mem_location_t gpu = {MC_MEM_LOCATION_TYPE_DEVICE, 0};
static const mc_mem_location_t host = {MC_MEM_LOCATION_TYPE_HOST, 0};

/* A batch is one call per range, in order: synchronous but for the last,
 * which carries the payload; locations apply from their start. */
static void test_batch(mc_ctx_t *ctx) {
    const void *p[] = {M(0x2000), M(0), M(0x10000 + 100)};
    size_t n[] = {0x1000, 0x1000, 1000};
    mc_mem_location_t locs[] = {gpu, host};
    size_t starts[] = {0, 2};
    size_t same[] = {0, 0};
    size_t from1[] = {1};
    size_t down[] = {0, 2, 1};
    size_t past[] = {0, 3};
    mc_mem_location_t locs3[] = {gpu, host, gpu};
    const void *mid[] = {M(0), (const void *)0x10008000000ULL, M(0x1000)};
    uint32_t payload;

    log_len = 0;
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, locs, starts, 2, 0, &stream) == MC_OK);
    payload = stream.prefetch_payload;
    EXPECT(log_len == 3);
    EXPECT(log_[0].base == MANAGED + 0x2000 && log_[0].semaphore == 0 && log_[0].uuid0 == 0x76);
    EXPECT(log_[1].base == MANAGED && log_[1].semaphore == 0 && log_[1].uuid0 == 0x76);
    EXPECT(log_[2].base == MANAGED + 0x10000 && log_[2].length == 0x1000);
    EXPECT(log_[2].uuid0 == NV_PROCESSOR_UUID_CPU_DEFAULT.uuid[0]);
    EXPECT(log_[2].semaphore == (NvU64)(uintptr_t)&pool[0] && log_[2].payload == payload);
    pool[0] = payload;

    /* Of two locations with the same start, the first applies (memory/mem_claims_managed). */
    log_len = 0;
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 2, locs, same, 2, 0, &stream) == MC_OK);
    EXPECT(log_len == 2 && log_[0].uuid0 == 0x76 && log_[1].uuid0 == 0x76);
    pool[0] = stream.prefetch_payload;

    /* Refused before any call. */
    log_len = 0;
    payload = stream.prefetch_payload;
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 0, locs, starts, 1, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, locs, starts, 0, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 1, locs, starts, 2, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, locs, from1, 1, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, locs3, down, 3, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, locs, past, 2, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, nullptr, starts, 2, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, mid, n, 3, locs, starts, 1, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_discard_batch(ctx, mid, n, 3, 0, &stream) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, locs, starts, 2, 1, &stream) == MC_EINVAL);
    EXPECT(mc_mem_discard_batch(ctx, p, n, 3, 1, &stream) == MC_EINVAL);
    EXPECT(mc_mem_discard_and_prefetch_batch(ctx, p, n, 3, locs, starts, 2, 1, &stream) ==
           MC_EINVAL);
    EXPECT(log_len == 0 && stream.prefetch_payload == payload);

    /* The NULL and legacy streams are refused with no call, as libcuda refuses them (mem_batch,
     * null-stream and legacy-stream). */
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, locs, starts, 2, 0, nullptr) == MC_EINVAL);
    EXPECT(mc_mem_prefetch_batch(ctx, p, n, 3, locs, starts, 2, 0, MC_STREAM_LEGACY) == MC_EINVAL);
    EXPECT(mc_mem_discard_batch(ctx, p, n, 3, 0, nullptr) == MC_EINVAL);
    EXPECT(mc_mem_discard_batch(ctx, p, n, 3, 0, MC_STREAM_LEGACY) == MC_EINVAL);
    EXPECT(mc_mem_discard_and_prefetch_batch(ctx, p, n, 3, locs, starts, 2, 0, nullptr) ==
           MC_EINVAL);
    EXPECT(mc_mem_discard_and_prefetch_batch(ctx, p, n, 3, locs, starts, 2, 0, MC_STREAM_LEGACY) ==
           MC_EINVAL);
    EXPECT(log_len == 0 && stream.prefetch_payload == payload);
}

/* A discard acts on whole pages, with UNMAP, takes no payload, and waits for
 * the stream's prefetches; discard-and-prefetch discards first, unflagged. */
static void test_discard(mc_ctx_t *ctx) {
    const void *p[] = {M(100), M(0x3000)};
    size_t n[] = {0x2000, 0x1000};
    const void *tiny[] = {M(100)};
    size_t tinyn[] = {1000};
    size_t start = 0;
    uint32_t payload = stream.prefetch_payload;

    log_len = 0;
    EXPECT(mc_mem_discard_batch(ctx, p, n, 2, 0, &stream) == MC_OK);
    EXPECT(log_len == 2 && log_[0].kind == 'd' && log_[0].flags == UVM_DISCARD_FLAGS_UNMAP);
    EXPECT(log_[0].base == MANAGED + 0x1000 && log_[0].length == 0x1000);
    EXPECT(log_[1].base == MANAGED + 0x3000 && log_[1].length == 0x1000);
    EXPECT(mc_mem_discard_batch(ctx, tiny, tinyn, 1, 0, &stream) == MC_OK && log_len == 2);
    EXPECT(stream.prefetch_payload == payload);

    /* Behind a migration still running, the discard waits for it. */
    log_len = 0;
    EXPECT(mc_mem_prefetch(ctx, M(0), 4096, gpu, nullptr) == MC_OK && log_len == 1);
    EXPECT(mc_mem_discard_batch(ctx, p, n, 2, 0, &stream) == MC_OK);
    EXPECT(logged() == 1 && mc__prefetch_query(&stream) == MC_ENOTREADY);
    pool[0] = stream.prefetch_payload;
    EXPECT(log_reach(3) && log_[1].kind == 'd');
    mc__prefetch_wait(&stream);
    EXPECT(mc__prefetch_query(&stream) == MC_OK);

    log_len = 0;
    EXPECT(mc_mem_discard_and_prefetch_batch(ctx, p, n, 2, &gpu, &start, 1, 0, &stream) == MC_OK);
    EXPECT(log_len == 4 && log_[0].kind == 'd' && log_[0].flags == 0 && log_[1].kind == 'd');
    EXPECT(log_[2].kind == 'm' && log_[2].base == MANAGED && log_[2].semaphore == 0);
    EXPECT(log_[3].base == MANAGED + 0x3000 && log_[3].payload == stream.prefetch_payload);
    pool[0] = stream.prefetch_payload;
}

/* An event recorded after a prefetch completes once the migration has. */
static void test_event(mc_ctx_t *ctx) {
    mc_event_t *ev = nullptr;

    EXPECT(mc_event_create(ctx, &ev, 0) == MC_OK);
    EXPECT(mc_mem_prefetch(ctx, M(0), 4096, gpu, nullptr) == MC_OK);
    EXPECT(mc_event_record(ctx, ev, nullptr) == MC_OK);
    EXPECT(mc_event_query(ctx, ev) == MC_ENOTREADY);
    pool[0] = stream.prefetch_payload;
    gpu_sema = ev->at.payload; /* the GPU has run the record's submission */
    EXPECT(mc_event_query(ctx, ev) == MC_OK && mc_event_synchronize(ctx, ev) == MC_OK);
    EXPECT(mc_event_destroy(ctx, ev) == MC_OK);
}

/* A prefetch queued behind work that faults is still made once the fault ends
 * that work; once the stream has faulted, a prefetch returns the fault and
 * makes nothing (libcuda, module/fault_prefetch). */
static void test_fault(mc_ctx_t *ctx) {
    static NvNotification notifier;
    struct timespec t = {.tv_nsec = 20000000};
    int before = calls();

    ce.error_notifier = &notifier;
    ce.sema_payload = gpu_sema + 1;
    stream.last = (mc_point_t){&ce, ce.sema_payload};
    EXPECT(mc_mem_prefetch(ctx, M(0), 4096, gpu, nullptr) == MC_OK);
    nanosleep(&t, nullptr);
    EXPECT(calls() == before);

    notifier.info32 = ROBUST_CHANNEL_FIFO_ERROR_MMU_ERR_FLT;
    notifier.status = 1;
    EXPECT(calls_reach(before + 1) && !pthread_equal(last.thread, pthread_self()));
    EXPECT(last.payload == stream.prefetch_payload);
    pool[0] = stream.prefetch_payload;

    EXPECT(mc_mem_prefetch(ctx, M(0), 4096, gpu, nullptr) == MC_EILLEGAL_ADDRESS);
    EXPECT(calls() == before + 1);
}

/* Before mc_driver_init, and with no context: memory/mem_states. */
static void test_states(mc_ctx_t *ctx) {
    const void *null_range[1] = {};
    const void *p = (const void *)MANAGED;
    size_t n = 4096;
    int before = calls();

    /* Before init: a null range is refused first, anything else is not initialized. */
    EXPECT(mc_mem_discard_batch(ctx, null_range, &n, 1, 0, nullptr) == MC_EINVAL);
    EXPECT(mc_mem_discard_batch(ctx, &p, &n, 1, 0, nullptr) == MC_ENOT_INITIALIZED);
    EXPECT(prefetch(ctx, MANAGED, 4096, MC_MEM_LOCATION_TYPE_DEVICE, 0) == MC_ENOT_INITIALIZED);
    mc__process_ready(); /* the contexts below are built by hand */

    /* No context: the stream's, or none for the default stream. */
    EXPECT(prefetch(nullptr, MANAGED, 4096, MC_MEM_LOCATION_TYPE_DEVICE, 0) == MC_ECONTEXT);
    EXPECT(calls() == before);
    log_len = 0;
    EXPECT(mc_mem_discard_batch(nullptr, &p, &n, 1, 0, &stream) == MC_OK);
    EXPECT(log_len == 1 && log_[0].kind == 'd' && log_[0].base == MANAGED);
}

int main(void) {
    mc_ctx_t *ctx = make_ctx();

    test_states(ctx);

    test_idle(ctx);
    test_busy(ctx);
    test_refused(ctx);
    test_batch(ctx);
    test_discard(ctx);
    test_event(ctx);
    test_fault(ctx);
    mc__prefetch_fini(ctx);
    EXPECT(pool_frees == 1 && ctx->prefetcher == nullptr);

    free(ctx->blocks[0].hints);
    free(ctx->allocs);
    free(ctx->blocks);
    free(ctx);

    if (failures != 0) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    puts("mc_prefetch_test: ok");
    return 0;
}
