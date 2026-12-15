/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream/prefetch.c — mc_mem_prefetch and the batch calls: migrate and discard
 * managed memory in stream order, as cuMemPrefetchAsync,
 * cuMemPrefetchBatchAsync, cuMemDiscardBatchAsync and
 * cuMemDiscardAndPrefetchBatchAsync do.
 *
 * libcuda, measured on an A2 (615.71.09, probes/memory/mem_prefetch and
 * mem_batch in libcuda-research):
 *   - a prefetch is one asynchronous UVM_MIGRATE over the host pages the
 *     range touches, which writes a payload to the stream's cell of a UVM
 *     semaphore pool when it completes; each stream has a cell and a payload
 *     counting up from 1;
 *   - a batch is one UVM call per range, in the order given, every range
 *     checked before the first: a discard batch one UVM_DISCARD (UNMAP)
 *     each; a prefetch batch one UVM_MIGRATE each, synchronous but for the
 *     last, which takes the batch's payload; a discard-and-prefetch batch
 *     every discard (no flags), then every migration;
 *   - on a stream with nothing outstanding the caller makes the calls; on a
 *     busy stream the call returns at once and one libcuda thread, for every
 *     stream, makes them when the stream's earlier work has retired.  A
 *     prefetch still migrating is outstanding work: the next batch waits for
 *     its payload (mem_prefetch_race), so the stream's cell never has two
 *     releases in flight, which UVM could land in either order;
 *   - work queued after a prefetch does not wait for it on the GPU (UVM
 *     orders access to pages in flight); synchronizing the stream, or an
 *     event recorded after it, does;
 *   - the destination is the GPU's UUID with NUMA node 0, or the CPU's with
 *     the calling thread's node (HOST, HOST_NUMA_CURRENT) or the one given
 *     (HOST_NUMA);
 *   - an error from UVM is not returned: the call still succeeds, and libcuda
 *     writes the payload UVM did not (mem_prefetch_cell);
 *   - after a fault the call returns it and makes nothing; one queued behind
 *     the faulting work is still made once the fault ends it, and its
 *     payload lands (module/fault_prefetch).
 * libcuda queues a semaphore release on the busy stream for its thread to
 * wait on; libmc's channels already count their submissions, so the worker
 * waits on the stream's own semaphore and the stream gets no extra work.
 * libcuda does not wait for a deferred discard when the stream is
 * synchronized; libmc does.  A batch on the NULL or legacy stream is refused
 * with no call, as libcuda refuses it (mem_batch: null-stream, legacy-stream).
 */
#define _GNU_SOURCE /* getcpu: the calling thread's NUMA node, as libcuda passes it */

#include "stream/prefetch.h"

#include "base/log.h"
#include "base/page.h"
#include "channel/submit.h"
#include "context/context.h"
#include "driver/uvm.h"
#include "gpu/vaspace.h"
#include "memory/advise.h"
#include "memory/block.h"
#include "stream/stream.h"

#include <mc/mc.h>

#include <nvCpuUuid.h>
#include <nvstatus.h>
#include <uvm_types.h>

#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define POOL_BYTES (2ULL << 20)

typedef enum {
    OP_DISCARD,
    OP_MIGRATE
} op_kind_t;

typedef struct {
    op_kind_t kind;
    NvU64 base;
    NvU64 length;
    NvU64 discard_flags;
    NvU8 uuid[NV_UUID_LEN];
    NvS32 node;
} op_t;

/* A batch's UVM calls, made once `after` has retired `after_payload` and
 * the stream's cell has reached `cell_after`. */
typedef struct job {
    struct job *next;
    const mc_stream_t *stream; /* compared only: the stream may be gone once the job is done */
    const mc_channel_t *after;
    uint32_t after_payload;
    volatile uint32_t *cell;
    NvU64 cell_va;
    uint32_t cell_after;
    uint32_t payload; /* the last migration's; 0 when the batch has none */
    size_t n_ops;
    op_t ops[];
} job_t;

/* The context's semaphore pool, and the worker that makes the batches of busy
 * streams, in the order they were asked for.
 *
 * Threads and locking.
 *   - Caller threads make every public call.  submit() builds a job and runs it
 *     on the caller, or queues it for the worker.  Queries and waits read the
 *     cells on the caller.
 *   - The worker is one thread, started lazily by the first submit() that has to
 *     queue a job.  It runs queued jobs in order and exits once mc__prefetch_fini
 *     has set `stop` and the queue is empty.
 *   - `lock` guards the job list (head, tail, each job's next), `running`, `stop`
 *     and `thread`.  A job is complete before it is linked, under the lock.
 *   - Caller thread only: `cells` and each stream's prefetch_cell and
 *     prefetch_payload.  The worker never reads a stream; a job carries copies of
 *     what it needs.  It does read the waits of a job's channel, which name
 *     pool channels, alive until mc__prefetch_fini has joined it.
 *   - mc__prefetch_fini sets `stop` and joins the worker, so every queued prefetch
 *     runs before the streams and the pool go.
 *   - The worker waits by polling in 10 us steps.  What it waits for is memory the
 *     GPU and UVM write (the channel's semaphore, the stream's cell), and nothing
 *     signals the host when they change. */
struct mc_prefetcher {
    int uvm_fd;          /* set once, by mc__prefetch_init */
    NvU64 pool;          /* the semaphore pool's base VA; set once */
    uint32_t cells;      /* cells handed out from the pool's start; caller thread */
    pthread_mutex_t lock;
    pthread_cond_t wake; /* signalled under `lock` when a job is queued or on stop */
    job_t *head;         /* lock: the job the worker is on, or next */
    job_t *tail;         /* lock */
    bool running;        /* lock: the worker thread exists */
    bool stop;           /* lock */
    pthread_t thread;    /* created under `lock`; joined by mc__prefetch_fini */
};

static bool reached(volatile const uint32_t *cell, uint32_t payload) {
    return (int32_t)(*cell - payload) >= 0;
}

static void pause_briefly(void) {
    struct timespec t = {.tv_nsec = 10000};

    nanosleep(&t, nullptr);
}

/* Make the batch's calls.  UVM writes the payload when the last migration
 * completes; when UVM refuses it, nothing will, so the payload is written
 * here and the stream does not wait for a migration that never started. */
static void run(int uvm_fd, const job_t *j) {
    for (size_t i = 0; i < j->n_ops; i++) {
        const op_t *op = &j->ops[i];
        bool last = i + 1 == j->n_ops && j->payload != 0;
        NV_STATUS st;

        if (op->kind == OP_DISCARD) {
            st = mc__uvm_discard(uvm_fd, op->base, op->length, op->discard_flags);
        } else {
            st = mc__uvm_migrate(uvm_fd, op->base, op->length, op->uuid, op->node,
                                 last ? j->cell_va : 0, last ? j->payload : 0);
        }

        if (st != NV_OK) {
            MC_WARN_LOG("mc_mem_%s(0x%" NvU64_fmtx "+0x%" NvU64_fmtx "): status=0x%x",
                        op->kind == OP_DISCARD ? "discard" : "prefetch", op->base, op->length, st);
            if (last) {
                *j->cell = j->payload;
            }
        }
    }
}

static bool ready(const job_t *j) {
    return (j->after == nullptr || mc__channel_retired(j->after, j->after_payload)) &&
           reached(j->cell, j->cell_after);
}

/* Whether the job's channel will run nothing more.  Its waits may name other
 * channels of the pool, which live as long as the context. */
static bool broken(mc_prefetcher_t *pf, const job_t *j) {
    pthread_mutex_lock(&pf->lock);
    bool b = j->after != nullptr && mc__channel_fault_status(j->after) != MC_OK;
    pthread_mutex_unlock(&pf->lock);
    return b;
}

/* Wait until the job may run, then run it.  A fault ends the channel's
 * earlier work, and the calls are still made, as libcuda's thread makes them
 * (fault_prefetch); the stream's earlier prefetches still land first. */
static void run_when_ready(mc_prefetcher_t *pf, const job_t *j) {
    while (!ready(j) && !broken(pf, j)) {
        pause_briefly();
    }

    while (!reached(j->cell, j->cell_after)) {
        pause_briefly();
    }

    run(pf->uvm_fd, j);
}

static void *work(void *arg) {
    mc_prefetcher_t *pf = arg;
    job_t *j;

    pthread_mutex_lock(&pf->lock);
    for (;;) {
        while (pf->head == nullptr && !pf->stop) {
            pthread_cond_wait(&pf->wake, &pf->lock);
        }

        j = pf->head;
        if (j == nullptr) {
            break;
        }

        pthread_mutex_unlock(&pf->lock);
        run_when_ready(pf, j);
        pthread_mutex_lock(&pf->lock);
        pf->head = j->next;
        if (pf->head == nullptr) {
            pf->tail = nullptr;
        }

        free(j);
    }

    pthread_mutex_unlock(&pf->lock);
    return nullptr;
}

/* Make the semaphore pool: POOL_BYTES of cells that UVM writes as migrations
 * complete, one per stream.  It sits in the context's VA pool, among its own
 * objects, and not in a managed window: a managed window would take the space
 * libcuda's managed memory starts at (probes/memory/mem_managed_block).  The
 * pool is mapped in two steps, as libcuda does it: the pool's own reservation
 * first, then the UVM fd's mapping of it, which is validated.  An mmap of the
 * UVM fd with no range behind it would make a managed range instead.  2 MiB is
 * one big page of the VA pool, the granularity its reservations use.
 *
 * Cells are handed out from the start and never recycled, so a stream
 * destroyed later does not return its cell (give_cell). */
static NvU64 pool_make(const mc_ctx_t *ctx) {
    void *at = mc__va_pool_reserve(POOL_BYTES, "prefetch semaphores");
    NvU64 va = (NvU64)(uintptr_t)at;

    if (at == nullptr) {
        return 0;
    }

    if (mc__uvm_alloc_semaphore_pool(ctx->uvm_fd, va, POOL_BYTES, ctx->gpu_inst_uuid) != NV_OK) {
        mc__va_pool_unmap(at, POOL_BYTES);
        return 0;
    }

    if (!mc__va_window_back(va, POOL_BYTES, ctx->uvm_fd) ||
        mc__uvm_validate_va_range(ctx->uvm_fd, va, POOL_BYTES) != NV_OK) {
        mc__va_pool_unmap(at, POOL_BYTES);
        mc__uvm_free_range(ctx->uvm_fd, va, "sema_pool");
        return 0;
    }

    return va;
}

static void pool_release(const mc_prefetcher_t *pf) {
    mc__va_pool_unmap((void *)(uintptr_t)pf->pool, POOL_BYTES);
    mc__uvm_free_range(pf->uvm_fd, pf->pool, "sema_pool");
}

mc_prefetcher_t *mc__prefetch_init(mc_ctx_t *ctx) {
    mc_prefetcher_t *pf = ctx->prefetcher;

    if (pf != nullptr) {
        return pf;
    }

    pf = calloc(1, sizeof(*pf));
    if (pf == nullptr) {
        return nullptr;
    }

    pf->uvm_fd = ctx->uvm_fd;
    pf->pool = pool_make(ctx);
    if (pf->pool == 0) {
        free(pf);
        return nullptr;
    }

    pthread_mutex_init(&pf->lock, nullptr);
    pthread_cond_init(&pf->wake, nullptr);
    ctx->prefetcher = pf;
    return pf;
}

volatile uint32_t *mc__prefetch_take_cell(mc_ctx_t *ctx) {
    mc_prefetcher_t *pf = mc__prefetch_init(ctx);

    if (pf == nullptr || pf->cells == POOL_BYTES / sizeof(uint32_t)) {
        return nullptr;
    }

    return (volatile uint32_t *)(uintptr_t)(pf->pool + pf->cells++ * sizeof(uint32_t));
}

/* The stream's cell, handed out on its first batch. */
static bool give_cell(mc_prefetcher_t *pf, mc_stream_t *s) {
    if (s->prefetch_cell != nullptr) {
        return true;
    }

    if (pf->cells == POOL_BYTES / sizeof(uint32_t)) {
        return false;
    }

    s->prefetch_cell = (volatile uint32_t *)(uintptr_t)(pf->pool + pf->cells++ * sizeof(uint32_t));
    return true;
}

static bool queued_for(const mc_prefetcher_t *pf, const mc_stream_t *s) {
    for (const job_t *j = pf->head; j != nullptr; j = j->next) {
        if (j->stream == s) {
            return true;
        }
    }

    return false;
}

static bool valid_location(const mc_ctx_t *ctx, mc_mem_location_t location) {
    return location.type == MC_MEM_LOCATION_TYPE_HOST ||
           location.type == MC_MEM_LOCATION_TYPE_HOST_NUMA ||
           location.type == MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT ||
           (location.type == MC_MEM_LOCATION_TYPE_DEVICE && location.id == ctx->device_index);
}

/* The migration's destination: a GPU with node 0, or the CPU with a node. */
static void destination(const mc_ctx_t *ctx, mc_mem_location_t location, op_t *op) {
    unsigned cpu = 0;
    unsigned node = 0;

    if (location.type == MC_MEM_LOCATION_TYPE_DEVICE) {
        memcpy(op->uuid, ctx->gpu_inst_uuid, NV_UUID_LEN);
        op->node = 0;
        return;
    }

    memcpy(op->uuid, NV_PROCESSOR_UUID_CPU_DEFAULT.uuid, NV_UUID_LEN);
    if (location.type == MC_MEM_LOCATION_TYPE_HOST_NUMA) {
        op->node = location.id;
    } else {
        op->node = getcpu(&cpu, &node) == 0 ? (NvS32)node : -1;
    }
}

/* What a batch asks for. */
typedef struct {
    const void *const *ptrs;
    const size_t *sizes;
    size_t count;
    const mc_mem_location_t *locations; /* nullptr: discard only */
    const size_t *starts;
    size_t n_locations;
    bool discard;
} batch_t;

/* The locations: one at least, applied from starts[k], the first from 0;
 * of several with the same start, the first applies. */
static bool valid_locations(const mc_ctx_t *ctx, const batch_t *b) {
    if (b->n_locations == 0 || b->n_locations > b->count || b->starts == nullptr ||
        b->starts[0] != 0) {
        return false;
    }

    for (size_t k = 0; k < b->n_locations; k++) {
        if (!valid_location(ctx, b->locations[k]) || b->starts[k] >= b->count ||
            (k > 0 && b->starts[k] < b->starts[k - 1])) {
            return false;
        }
    }

    return true;
}

static mc_mem_location_t location_of(const batch_t *b, size_t i) {
    size_t k = b->n_locations - 1;

    while (b->starts[k] > i) {
        k--;
    }

    /* The first of a repeated start, as libcuda's (memory/mem_claims_managed,
     * cuMemDiscardAndPrefetchBatchAsync/idx-repeat/attr). */
    while (k > 0 && b->starts[k - 1] == b->starts[k]) {
        k--;
    }

    return b->locations[k];
}

/* A discard keeps the pages the range only partly covers: it acts on the
 * whole pages inside it, or on none.  libcuda rounds the same way but
 * passes UVM a negative length when no page is whole. */
static bool discard_op(const void *ptr, size_t n, NvU64 flags, op_t *op) {
    NvU64 page = mc__page_bytes();
    NvU64 p = (NvU64)(uintptr_t)ptr;
    NvU64 base = mc__align_up(p, page);
    NvU64 end = mc__align_down(p + n, page);

    if (end <= base) {
        return false;
    }

    *op = (op_t){.kind = OP_DISCARD, .base = base, .length = end - base, .discard_flags = flags};
    return true;
}

/* Check every range, then build the batch's job: its discards, then its
 * migrations, each recorded for the range queries.  The pages are resolved once,
 * in the check, and the build uses those results. */
static mc_status_t build(mc_ctx_t *ctx, const batch_t *b, job_t **out) {
    bool migrate = b->locations != nullptr;
    mc_managed_pages_t *pages;
    size_t n = 0;
    job_t *j;

    if (b->count == 0 || b->ptrs == nullptr || b->sizes == nullptr ||
        (migrate && !valid_locations(ctx, b))) {
        return MC_EINVAL;
    }

    pages = calloc(b->count, sizeof(*pages));
    if (pages == nullptr) {
        return MC_EALLOC;
    }

    for (size_t i = 0; i < b->count; i++) {
        if (mc__managed_pages(ctx, b->ptrs[i], b->sizes[i], &pages[i]) != MC_OK) {
            free(pages);
            return MC_EINVAL;
        }
    }

    j = calloc(1, sizeof(*j) + (b->discard + migrate) * b->count * sizeof(op_t));
    if (j == nullptr) {
        free(pages);
        return MC_EALLOC;
    }

    /* The discard flags follow libcuda's two batch kinds (see the top of this
     * file).  A discard batch unmaps its pages, UVM_DISCARD_FLAGS_UNMAP.  A
     * discard-and-prefetch batch discards with no flags, leaving the pages in
     * place for the migrations that follow it. */
    for (size_t i = 0; b->discard && i < b->count; i++) {
        n += discard_op(b->ptrs[i], b->sizes[i], migrate ? 0 : UVM_DISCARD_FLAGS_UNMAP, &j->ops[n]);
    }

    for (size_t i = 0; migrate && i < b->count; i++, n++) {
        mc_mem_location_t loc = location_of(b, i);

        j->ops[n] = (op_t){.kind = OP_MIGRATE, .base = pages[i].base, .length = pages[i].length};
        destination(ctx, loc, &j->ops[n]);
        mc__managed_record_prefetch(&pages[i], loc);
    }

    free(pages);
    j->n_ops = n;
    *out = j;
    return MC_OK;
}

/* Run the job now on an idle stream, else queue it for the worker. */
static mc_status_t submit(mc_ctx_t *ctx, const batch_t *b, mc_stream_t *stream) {
    mc_point_t at;
    mc_prefetcher_t *pf;
    mc_stream_t *s;
    mc_status_t st;
    job_t *j;

    if (ctx == nullptr) {
        return MC_ECONTEXT;
    }

    if (mc__stream_foreign(ctx, stream)) {
        return MC_EINVAL;
    }

    st = build(ctx, b, &j);
    if (st != MC_OK) {
        return st;
    }

    s = mc__stream_resolve(ctx, stream);
    st = s != nullptr ? mc__stream_fault_status(s) : MC_OK;
    if (st != MC_OK) {
        free(j);
        return st;
    }

    pf = mc__prefetch_init(ctx);
    if (s == nullptr || pf == nullptr || !give_cell(pf, s)) {
        free(j);
        return MC_EALLOC;
    }

    st = mc__stream_point(s, &at);
    if (st != MC_OK) {
        free(j);
        return st;
    }

    j->stream = s;
    j->after = at.ch;
    j->after_payload = at.payload;
    j->cell = s->prefetch_cell;
    j->cell_va = (NvU64)(uintptr_t)s->prefetch_cell;
    j->cell_after = s->prefetch_payload;
    if (b->locations != nullptr) {
        j->payload = ++s->prefetch_payload;
    }

    pthread_mutex_lock(&pf->lock);
    if (!queued_for(pf, s) && ready(j)) {
        pthread_mutex_unlock(&pf->lock);
        run(pf->uvm_fd, j);
        free(j);
        return MC_OK;
    }

    if (!pf->running) {
        pf->running = pthread_create(&pf->thread, nullptr, work, pf) == 0;
    }

    if (!pf->running) {
        /* No thread: order it by waiting here instead. */
        pthread_mutex_unlock(&pf->lock);
        MC_WARN_LOG("mc_mem_prefetch: no worker thread; waiting for the stream");
        run_when_ready(pf, j);
        free(j);
        return MC_OK;
    }

    if (pf->tail != nullptr) {
        pf->tail->next = j;
    } else {
        pf->head = j;
    }

    pf->tail = j;
    pthread_cond_signal(&pf->wake);
    pthread_mutex_unlock(&pf->lock);
    return MC_OK;
}

/* The legacy NULL stream, which every batch call refuses (mem_batch, null-stream and
 * legacy-stream); the per-thread stream is accepted. */
static bool legacy_stream(const mc_stream_t *stream) {
    return stream == nullptr || stream == MC_STREAM_LEGACY;
}

/* A null pointer among a batch's ranges, which libcuda refuses before it asks whether it is
 * initialized (memory/mem_states, pre_init). */
static bool null_range(const void *const *ptrs, size_t count) {
    for (size_t i = 0; ptrs != nullptr && i < count; i++) {
        if (ptrs[i] == nullptr) {
            return true;
        }
    }

    return false;
}

mc_status_t mc_mem_prefetch(mc_ctx_t *ctx, const void *ptr, size_t n, mc_mem_location_t location,
                            mc_stream_t *stream) {
    MC_CTX_GUARD(ctx);
    ctx = mc__stream_ctx(ctx, stream);
    size_t start = 0;
    batch_t b = {.ptrs = &ptr,
                 .sizes = &n,
                 .count = 1,
                 .locations = &location,
                 .starts = &start,
                 .n_locations = 1};

    /* libcuda's single prefetch names a bad device; its batch does not
     * (memory/mem_prefetch, mem_batch: device-7). */
    if (ctx != nullptr && location.type == MC_MEM_LOCATION_TYPE_DEVICE &&
        location.id != ctx->device_index) {
        return MC_EDEVICE;
    }

    return submit(ctx, &b, stream);
}

mc_status_t mc_mem_prefetch_batch(mc_ctx_t *ctx, const void *const *ptrs, const size_t *sizes,
                                  size_t count, const mc_mem_location_t *locations,
                                  const size_t *location_starts, size_t location_count,
                                  unsigned long long flags, mc_stream_t *stream) {
    if (null_range(ptrs, count)) {
        return MC_EINVAL;
    }

    MC_CTX_GUARD(ctx);
    ctx = mc__stream_ctx(ctx, stream);
    batch_t b = {.ptrs = ptrs,
                 .sizes = sizes,
                 .count = count,
                 .locations = locations,
                 .starts = location_starts,
                 .n_locations = location_count};

    return locations == nullptr || flags != 0 || legacy_stream(stream) ? MC_EINVAL
                                                                       : submit(ctx, &b, stream);
}

mc_status_t mc_mem_discard_batch(mc_ctx_t *ctx, const void *const *ptrs, const size_t *sizes,
                                 size_t count, unsigned long long flags, mc_stream_t *stream) {
    if (null_range(ptrs, count)) {
        return MC_EINVAL;
    }

    MC_CTX_GUARD(ctx);
    ctx = mc__stream_ctx(ctx, stream);
    batch_t b = {.ptrs = ptrs, .sizes = sizes, .count = count, .discard = true};

    return flags != 0 || legacy_stream(stream) ? MC_EINVAL : submit(ctx, &b, stream);
}

mc_status_t mc_mem_discard_and_prefetch_batch(mc_ctx_t *ctx, const void *const *ptrs,
                                              const size_t *sizes, size_t count,
                                              const mc_mem_location_t *locations,
                                              const size_t *location_starts, size_t location_count,
                                              unsigned long long flags, mc_stream_t *stream) {
    if (null_range(ptrs, count)) {
        return MC_EINVAL;
    }

    MC_CTX_GUARD(ctx);
    ctx = mc__stream_ctx(ctx, stream);
    batch_t b = {.ptrs = ptrs,
                 .sizes = sizes,
                 .count = count,
                 .locations = locations,
                 .starts = location_starts,
                 .n_locations = location_count,
                 .discard = true};

    return locations == nullptr || flags != 0 || legacy_stream(stream) ? MC_EINVAL
                                                                       : submit(ctx, &b, stream);
}

bool mc__prefetch_done(volatile const uint32_t *cell, uint32_t payload) {
    return cell == nullptr || reached(cell, payload);
}

void mc__prefetch_wait_for(volatile const uint32_t *cell, uint32_t payload) {
    /* No timeout: a large migration takes as long as it takes, and a refused
     * one has its payload written for it. */
    while (!mc__prefetch_done(cell, payload)) {
        pause_briefly();
    }
}

mc_status_t mc__prefetch_query(const mc_stream_t *s) {
    mc_prefetcher_t *pf = s->ctx->prefetcher;
    bool queued;

    if (!mc__prefetch_done(s->prefetch_cell, s->prefetch_payload)) {
        return MC_ENOTREADY;
    }

    if (pf == nullptr) {
        return MC_OK;
    }

    /* A discard has no payload: the stream waits for it to leave the queue. */
    pthread_mutex_lock(&pf->lock);
    queued = queued_for(pf, s);
    pthread_mutex_unlock(&pf->lock);
    return queued ? MC_ENOTREADY : MC_OK;
}

void mc__prefetch_forget(mc_ctx_t *ctx, const mc_stream_t *s) {
    mc_prefetcher_t *pf = ctx->prefetcher;

    if (pf == nullptr) {
        return;
    }

    pthread_mutex_lock(&pf->lock);
    for (job_t *j = pf->head; j != nullptr; j = j->next) {
        if (j->stream == s) {
            j->stream = nullptr;
        }
    }

    pthread_mutex_unlock(&pf->lock);
}

void mc__prefetch_wait(const mc_stream_t *s) {
    while (mc__prefetch_query(s) != MC_OK) {
        pause_briefly();
    }
}

void mc__prefetch_fini(mc_ctx_t *ctx) {
    mc_prefetcher_t *pf = ctx->prefetcher;

    if (pf == nullptr) {
        return;
    }

    pthread_mutex_lock(&pf->lock);
    pf->stop = true;
    pthread_cond_signal(&pf->wake);
    pthread_mutex_unlock(&pf->lock);
    if (pf->running) {
        pthread_join(pf->thread, nullptr);
    }

    pthread_cond_destroy(&pf->wake);
    pthread_mutex_destroy(&pf->lock);
    pool_release(pf);
    free(pf);
    ctx->prefetcher = nullptr;
}
