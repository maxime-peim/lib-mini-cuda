/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_mempool_test — the stream-ordered pool places, reuses, grows and releases
 * as libcuda's default pool did on an A2 (probes/memory/mem_pool_reuse):
 * 512-byte first fit from the range's base, 32 MiB chunks added at the end
 * by what the free run there lacks, a freed piece reused at once by its
 * stream and by another only after an event or once the free has run, free
 * chunks at the end released down to the threshold.  No GPU: RM, UVM and
 * the address space are fakes, and a channel's semaphore is a variable the
 * test moves.
 *
 * The driver-call counts here are libmc's own unless a comment above a check
 * names the probe it was measured by.  Most checks assert the state the pool
 * ends in.
 */
#include "base/limits.h"
#include "channel/submit.h"
#include "context/context.h"
#include "gpu/gpu.h"
#include "gpu/process.h"
#include "memory/alloc.h"
#include "memory/pool/mempool.h"
#include "stream/mempool_marks.h"
#include "stream/pool.h"
#include "stream/stream.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <nvstatus.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define MIB(n) ((uint64_t)(n) << 20)
#define BASE 0x320000000ULL
#define HEAP 15745613824ULL /* the A2's, as RM reported it */

static int allocs;
static int maps;
static int unmaps;
static int frees;
static NvU64 reserve_size;
static NvU64 range_size;
static NvU64 range_base;
static NvU64 last_map;
static NvU64 last_hint;
static int reserves;
static int releases;
static int range_frees;
static int imports;
static NvU16 last_import_index;
static NvU16 last_import_count;
static int dup_checks;
static NvHandle last_free_parent;

/* Each map and unmap, in order: "m" or "u" and the first byte of the GPU's
 * UUID (0 for the pool's own GPU, 1 for the peer below). */
static char gpu_trace[256];

static void trace_gpu(char op, const NvU8 uuid[NV_UUID_LEN]) {
    size_t at = strlen(gpu_trace);

    snprintf(gpu_trace + at, sizeof(gpu_trace) - at, "%c%u ", op, (unsigned int)uuid[0]);
}

/* The process layer, faked: two devices, and device 1 as the peer. */
static mc_gpu_t peer_gpu = {.inst_uuid = {1}};
static int peer_links;
static int peer_unlinks;

mc_status_t __wrap_mc__gpu_count(int *count);
mc_status_t __wrap_mc__gpu_peer_link(const mc_gpu_t *owner, int peer, const mc_gpu_t **out);
void __wrap_mc__gpu_peer_unlink(const mc_gpu_t *owner, const mc_gpu_t *peer);

mc_status_t __wrap_mc__gpu_count(int *count) {
    *count = 2;
    return MC_OK;
}

mc_status_t __wrap_mc__gpu_peer_link(const mc_gpu_t *owner, int peer, const mc_gpu_t **out) {
    (void)owner;
    EXPECT(peer == 1);
    peer_links++;
    *out = &peer_gpu;
    return MC_OK;
}

void __wrap_mc__gpu_peer_unlink(const mc_gpu_t *owner, const mc_gpu_t *peer) {
    (void)owner;
    EXPECT(peer == &peer_gpu);
    peer_unlinks++;
}

/* The free markers' block, faked: made, mapped and released whole. */
#define MARKS_VA 0x7000000000ULL
#define MARKS_HANDLE 0x777U
static int mark_blocks;
static int mark_maps;
static int mark_releases;
static bool mark_cached;

NV_STATUS __wrap_mc__rm_fb_heap(int ctl_fd, NvHandle client, NvHandle subdevice, NvU64 *out_free,
                                NvU64 *out_size);
NvU64 __wrap_mc__va_window_reserve(NvU64 size, NvU64 hint, NvU64 align);
NvU64 __wrap_mc__va_pool_end(void);
void __wrap_mc__va_window_release(NvU64 base, NvU64 size);
NV_STATUS __wrap_mc__uvm_create_external_range_at(int uvm_fd, NvU64 base, NvU64 size,
                                                  const char *label);
NV_STATUS __wrap_mc__rm_alloc_device_block(int ctl_fd, NvHandle root, NvHandle device, NvU64 size,
                                           bool cached, NvHandle *out_handle);
NV_STATUS __wrap_mc__uvm_map_external_allocation_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                                    const NvU8 inst_uuid[NV_UUID_LEN],
                                                    NvHandle hMemory, NvU64 base, NvU64 size,
                                                    NvU64 offset, const char *label);
NV_STATUS __wrap_mc__uvm_unmap_buffer(int uvm_fd, const NvU8 inst_uuid[NV_UUID_LEN], NvU64 base,
                                      NvU64 length, const char *label);
NV_STATUS __wrap_mc__rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent,
                                    NvHandle h_target, const char *label);
NV_STATUS __wrap_mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label);
NV_STATUS __wrap_mc__rm_export_object_info(int ctl_fd, NvHandle client, int fd,
                                           NvU16 *out_max_objects, NvU8 *out_metadata);
NV_STATUS __wrap_mc__rm_import_objects(int ctl_fd, NvHandle client, int fd, NvHandle parent,
                                       NvU16 index, NvU16 count, NvHandle *out_handles);
NV_STATUS __wrap_mc__rm_objects_are_duplicates(int ctl_fd, NvHandle client, NvHandle a, NvHandle b);

NV_STATUS __wrap_mc__rm_fb_heap(int ctl_fd, NvHandle client, NvHandle subdevice, NvU64 *out_free,
                                NvU64 *out_size) {
    (void)ctl_fd;
    (void)client;
    (void)subdevice;
    *out_free = HEAP;
    *out_size = HEAP;
    return NV_OK;
}

/* A one-GPU host's VA pool ends at MC_VA_POOL_BASE + MC_VA_POOL_BYTES(1); the first mempool's
 * hint is that end rounded up to a reservation boundary, BASE here. */
NvU64 __wrap_mc__va_pool_end(void) {
    return MC_VA_POOL_BASE + MC_VA_POOL_BYTES(1);
}

/* The address space is wherever it is asked to be. */
NvU64 __wrap_mc__va_window_reserve(NvU64 size, NvU64 hint, NvU64 align) {
    EXPECT(align == MIB(32));
    reserve_size = size;
    last_hint = hint;
    reserves++;
    return hint;
}

void __wrap_mc__va_window_release(NvU64 base, NvU64 size) {
    (void)base;
    EXPECT(size % MIB(512) == 0);
    releases++;
}

NV_STATUS __wrap_mc__uvm_create_external_range_at(int uvm_fd, NvU64 base, NvU64 size,
                                                  const char *label) {
    (void)uvm_fd;
    (void)label;
    range_base = base;
    range_size = size;
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_alloc_device_block(int ctl_fd, NvHandle root, NvHandle device, NvU64 size,
                                           bool cached, NvHandle *out_handle) {
    (void)ctl_fd;
    (void)root;
    (void)device;
    EXPECT(size == MIB(32) && cached);
    *out_handle = (NvHandle)(0x100 + allocs++);
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_map_external_allocation_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                                    const NvU8 inst_uuid[NV_UUID_LEN],
                                                    NvHandle hMemory, NvU64 base, NvU64 size,
                                                    NvU64 offset, const char *label) {
    (void)uvm_fd;
    (void)dev_fd;
    (void)h_client;
    (void)hMemory;
    (void)offset;
    (void)label;
    EXPECT(size == MIB(32));
    trace_gpu('m', inst_uuid);
    last_map = base;
    maps++;
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_unmap_buffer(int uvm_fd, const NvU8 inst_uuid[NV_UUID_LEN], NvU64 base,
                                      NvU64 length, const char *label) {
    (void)uvm_fd;
    (void)base;
    (void)label;
    EXPECT(length == MIB(32));
    trace_gpu('u', inst_uuid);
    unmaps++;
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent,
                                    NvHandle h_target, const char *label) {
    (void)ctl_fd;
    (void)h_root;
    (void)label;
    if (h_target == MARKS_HANDLE) {
        mark_releases++;
        return NV_OK;
    }

    last_free_parent = h_parent;
    frees++;
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label) {
    (void)uvm_fd;
    (void)label;
    if (base != MARKS_VA) {
        range_frees++;
    }

    return NV_OK;
}

#define EXPORTER_PID 4242ULL
#define EXPORTER_UID 0x0c187e0e08e677ULL

/* An exported pool's fd, as libcuda's export described a 29.3 GiB pool. */
NV_STATUS __wrap_mc__rm_export_object_info(int ctl_fd, NvHandle client, int fd,
                                           NvU16 *out_max_objects, NvU8 *out_metadata) {
    uint64_t meta[8] = {5, EXPORTER_PID, 3, EXPORTER_UID, 1, 25};

    (void)ctl_fd;
    (void)client;
    (void)fd;
    *out_max_objects = 939;
    memcpy(out_metadata, meta, sizeof(meta));
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_import_objects(int ctl_fd, NvHandle client, int fd, NvHandle parent,
                                       NvU16 index, NvU16 count, NvHandle *out_handles) {
    (void)ctl_fd;
    (void)client;
    (void)fd;
    (void)parent;
    last_import_index = index;
    last_import_count = count;
    for (NvU16 i = 0; i < count; i++) {
        out_handles[i] = (NvHandle)(0x900 + 0x10 * imports + i);
    }

    imports++;
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_objects_are_duplicates(int ctl_fd, NvHandle client, NvHandle a,
                                               NvHandle b) {
    (void)ctl_fd;
    (void)client;
    (void)a;
    (void)b;
    dup_checks++;
    return NV_OK;
}

void *__wrap_mc__va_pool_reserve(NvU64 size, const char *label);
void __wrap_mc__va_pool_unmap(void *ptr, NvU64 size);
NV_STATUS __wrap_mc__rm_alloc_sysmem_block_at(int ctl_fd, NvHandle root, NvHandle device, NvU64 va,
                                              NvU64 size, bool write_combined, NvHandle *out_handle,
                                              NvP64 *out_rm_map);
NV_STATUS __wrap_mc__rm_unmap_memory(int ctl_fd, NvHandle client, NvHandle device, NvHandle hmem,
                                     NvP64 rm_address);
NV_STATUS __wrap_mc__uvm_map_buffer_range_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                             const NvU8 gpu_uuid[NV_UUID_LEN], NvHandle h_mem,
                                             NvU64 va, NvU64 size, NvU64 offset, const char *label);

void *__wrap_mc__va_pool_reserve(NvU64 size, const char *label) {
    (void)label;
    EXPECT(size == MIB(2));
    return (void *)(uintptr_t)MARKS_VA;
}

void __wrap_mc__va_pool_unmap(void *ptr, NvU64 size) {
    EXPECT((uint64_t)(uintptr_t)ptr == MARKS_VA && size == MIB(2));
}

NV_STATUS __wrap_mc__rm_alloc_sysmem_block_at(int ctl_fd, NvHandle root, NvHandle device, NvU64 va,
                                              NvU64 size, bool write_combined, NvHandle *out_handle,
                                              NvP64 *out_rm_map) {
    (void)ctl_fd;
    (void)root;
    (void)device;
    EXPECT(va == MARKS_VA && size == MIB(2));
    mark_blocks++;
    mark_cached = !write_combined;
    *out_handle = MARKS_HANDLE;
    *out_rm_map = (NvP64)0x5000;
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_unmap_memory(int ctl_fd, NvHandle client, NvHandle device, NvHandle hmem,
                                     NvP64 rm_address) {
    (void)ctl_fd;
    (void)client;
    (void)device;
    (void)rm_address;
    EXPECT(hmem == MARKS_HANDLE);
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_map_buffer_range_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                             const NvU8 gpu_uuid[NV_UUID_LEN], NvHandle h_mem,
                                             NvU64 va, NvU64 size, NvU64 offset,
                                             const char *label) {
    (void)uvm_fd;
    (void)dev_fd;
    (void)h_client;
    (void)gpu_uuid;
    (void)offset;
    (void)label;
    EXPECT(h_mem == MARKS_HANDLE && va == MARKS_VA && size == MIB(2));
    mark_maps++;
    return NV_OK;
}

static volatile uint32_t sema[2];
static mc_stream_t streams[2];
static mc_channel_t chans[2]; /* each stream's channel */

static mc_ctx_t *make_ctx(void) {
    mc__process_ready(); /* the context is built by hand */
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));

    for (int i = 0; i < 2; i++) {
        streams[i].ctx = ctx;
        chans[i] = (mc_channel_t){.sema_ptr = &sema[i]};
        streams[i].gr = &chans[i];
        streams[i].mark = 0;
        streams[i].mark_unsent = false;
        streams[i].n_owed = 0;
        streams[i].last = (mc_point_t){};
    }

    streams[1].next = nullptr;
    ctx->memacct_asked = true; /* the RM call is not faked */
    ctx->h_client = 0x11;
    ctx->h_device = 0x22;
    ctx->default_stream = &streams[0];
    ctx->streams = &streams[1];
    return ctx;
}

static uint64_t addr(void *p) {
    return (uint64_t)(uintptr_t)p;
}

static uint64_t get64(mc_mem_pool_t *pool, mc_mem_pool_attr_t a) {
    uint64_t v = 0;

    EXPECT(mc_mem_pool_get_attribute(pool, a, &v) == MC_OK);
    return v;
}

static int get_int(mc_mem_pool_t *pool, mc_mem_pool_attr_t a) {
    int v = -1;

    EXPECT(mc_mem_pool_get_attribute(pool, a, &v) == MC_OK);
    return v;
}

static void set_int(mc_mem_pool_t *pool, mc_mem_pool_attr_t a, int v) {
    EXPECT(mc_mem_pool_set_attribute(pool, a, &v) == MC_OK);
}

/* The stream's latest submission, on its channel, is `payload`, and the
 * channel has retired `done`. */
static void at(int s, uint32_t payload, uint32_t done) {
    chans[s].sema_payload = payload;
    streams[s].last = (mc_point_t){payload != 0 ? &chans[s] : nullptr, payload};
    sema[s] = done;
}

/* A pointer's export data, laid out as libcuda's. */
static mc_mem_pool_ptr_export_t share(uint64_t uid, uint64_t offset, uint64_t size) {
    uint64_t w[8] = {EXPORTER_PID, 3, uid, offset, size, 0x30};
    mc_mem_pool_ptr_export_t d;

    memcpy(d.reserved, w, sizeof(w));
    return d;
}

/* The release a stream's next submission makes: the address and payload of
 * the semaphore it writes, or 0 for none. */
static uint64_t marked(mc_stream_t *s, uint32_t *payload) {
    uint32_t pb[16] = {};
    uint32_t *end = mc__mempool_write_marks(s, s->gr, pb);

    if (end == pb) {
        return 0;
    }

    /* SEM_ADDR_LO, SEM_ADDR_HI, SEM_PAYLOAD_LO follow the method header. */
    *payload = pb[3];
    return (uint64_t)pb[2] << 32 | pb[1];
}

/* The status-returning calls, as the tests use them: the pointer or pool, or
 * NULL on failure.  test_status checks the statuses themselves. */
static void *async_alloc(mc_ctx_t *ctx, size_t n, mc_stream_t *s) {
    void *p = nullptr;

    (void)mc_malloc_async(ctx, n, s, &p);
    return p;
}

static void *pool_alloc(mc_mem_pool_t *pool, size_t n, mc_stream_t *s) {
    void *p = nullptr;

    (void)mc_malloc_from_pool_async(pool, n, s, &p);
    return p;
}

static mc_mem_pool_t *device_pool(mc_ctx_t *ctx) {
    mc_mem_pool_t *pool = nullptr;

    (void)mc_device_mem_pool(ctx, &pool);
    return pool;
}

static mc_mem_pool_t *current_pool(mc_ctx_t *ctx) {
    mc_mem_pool_t *pool = nullptr;

    (void)mc_mem_pool_current(ctx, &pool);
    return pool;
}

static mc_mem_pool_t *pool_create(mc_ctx_t *ctx, const mc_mem_pool_props_t *props) {
    mc_mem_pool_t *pool = nullptr;

    (void)mc_mem_pool_create(ctx, props, &pool);
    return pool;
}

static mc_mem_pool_t *pool_import(mc_ctx_t *ctx, int fd) {
    mc_mem_pool_t *pool = nullptr;

    (void)mc_mem_pool_import(ctx, fd, 0, &pool);
    return pool;
}

static void *import_pointer(mc_mem_pool_t *pool, const mc_mem_pool_ptr_export_t *data) {
    void *p = nullptr;

    (void)mc_mem_pool_import_pointer(pool, data, &p);
    return p;
}

/* Free markers, as libcuda's (probes/memory/mem_pool_track). */
static void test_marks(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_stream_t *a = &streams[0];
    mc_stream_t *b = &streams[1];
    mc_stream_t c = {.ctx = ctx};
    volatile uint32_t sema_c = 0;
    uint32_t payload = 0;
    int blocks = mark_blocks;
    int released;
    void *p;
    void *q;

    mc_channel_t chan_c = {.sema_ptr = &sema_c};

    c.gr = &chan_c;

    /* The block on the first allocation, a slot per stream from +0x3ffc down. */
    p = async_alloc(ctx, 1, a);
    EXPECT(mark_blocks == blocks + 1 && mark_maps == blocks + 1 && mark_cached);
    q = async_alloc(ctx, 1, b);
    EXPECT(mark_blocks == blocks + 1 && marked(a, &payload) == 0);

    /* Two frees before the stream's next work: one release, of 2. */
    EXPECT(mc_free_async(ctx, p, a) == MC_OK);
    p = async_alloc(ctx, 1, a);
    EXPECT(mc_free_async(ctx, p, a) == MC_OK);
    EXPECT(marked(a, &payload) == MARKS_VA + 0x3ffc && payload == 2);
    EXPECT(marked(a, &payload) == 0);
    EXPECT(mc_free_async(ctx, q, b) == MC_OK);
    EXPECT(marked(b, &payload) == MARKS_VA + 0x3ff8 && payload == 1);

    /* A destroyed stream's slot goes to the next stream, its count going on. */
    mc__mempool_stream_gone(ctx, b);
    q = async_alloc(ctx, 1, &c);
    EXPECT(mc_free_async(ctx, q, &c) == MC_OK);
    EXPECT(marked(&c, &payload) == MARKS_VA + 0x3ff8 && payload == 2);

    released = mark_releases;
    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    EXPECT(ctx->marks.va == 0 && ctx->marks.count == nullptr && mark_releases == released + 1);
    free(ctx->allocs);
    free(ctx);
}

/* Ranges go after the last range of the newest reservation with room, else
 * of an older one, as libcuda's did (probes/memory/mem_pool_more). */
static void test_reservations(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_mem_pool_props_t p64 = {.max_size = MIB(64)};   /* a 128 MiB range */
    mc_mem_pool_props_t p160 = {.max_size = MIB(160)}; /* a 320 MiB range */
    NvU64 dev_end = BASE + 0x756000000ULL;
    NvU64 res1 = BASE + 0x760000000ULL;
    mc_mem_pool_t *a;
    mc_mem_pool_t *b;
    mc_mem_pool_t *c;
    mc_mem_pool_t *d;
    int n = reserves;

    EXPECT(device_pool(ctx) != nullptr && reserves == n + 1);
    a = pool_create(ctx, &p64);  /* 160 MiB of room: taken */
    EXPECT(a != nullptr && range_base == dev_end && reserves == n + 1);
    b = pool_create(ctx, &p64);  /* 32 MiB left: a new reservation */
    EXPECT(b != nullptr && range_base == res1 && reserves == n + 2);
    c = pool_create(ctx, &p160); /* the newest, 384 MiB of room */
    EXPECT(c != nullptr && range_base == res1 + MIB(128) && reserves == n + 2);

    /* a's range was the last of the older reservation: d takes its place,
     * the newest having 64 MiB left. */
    EXPECT(mc_mem_pool_destroy(a) == MC_OK);
    d = pool_create(ctx, &p64);
    EXPECT(d != nullptr && range_base == dev_end && reserves == n + 2);

    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    free(ctx->allocs);
    free(ctx);
}

/* A stream takes its own frees before a lower block another stream freed and
 * has run, as libcuda does (probes/memory/mem_pool_track, a/4). */
static void test_own_first(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_stream_t *s1 = &streams[0];
    mc_stream_t *s2 = &streams[1];
    void *low = async_alloc(ctx, 1, s2);
    void *high = async_alloc(ctx, 1, s1);
    void *p;

    EXPECT(addr(high) == addr(low) + 0x200);
    EXPECT(mc_free_async(ctx, low, s2) == MC_OK && mc_free_async(ctx, high, s1) == MC_OK);
    p = async_alloc(ctx, 1, s1);
    EXPECT(p == high);
    p = async_alloc(ctx, 1, s1);
    EXPECT(p == low);

    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    free(ctx->allocs);
    free(ctx);
}

/* A non-pool pointer in the allocation table, as mc_malloc_device leaves
 * one, for mc_free_async's later list. */
static void *plain_pointer(mc_ctx_t *ctx, uintptr_t va) {
    mc_alloc_t *slot = mc__alloc_table_insert(ctx);

    slot->ptr = (void *)va;
    slot->kind = MC_ALLOC_NONE;
    return slot->ptr;
}

/* What a stream's destroy and a synchronize do with its pending frees, as
 * libcuda's (libcuda-research memory/mem_free_destroy, A2, 615.71.09). */
static void test_destroy_frees(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_stream_t *s1 = &streams[0];
    mc_stream_t *s2 = &streams[1];
    mc_mem_pool_t *pool;
    void *p;
    void *q;

    /* alive/: a non-pool pointer goes at a synchronize of its own stream only. */
    p = plain_pointer(ctx, 0x7000000);
    at(1, 3, 3);
    EXPECT(mc_free_async(ctx, p, s2) == MC_OK);
    mc__mempool_synchronized(ctx, s1);
    EXPECT(mc__alloc_table_lookup(ctx, p) != nullptr);
    mc__mempool_synchronized(ctx, s2);
    EXPECT(mc__alloc_table_lookup(ctx, p) == nullptr);

    /* alloc/: its stream destroyed with the free run, the pointer goes then;
     * libcuda never frees it (an intended difference). */
    p = plain_pointer(ctx, 0x7100000);
    at(1, 4, 4);
    EXPECT(mc_free_async(ctx, p, s2) == MC_OK);
    mc__mempool_stream_gone(ctx, s2);
    EXPECT(mc__alloc_table_lookup(ctx, p) == nullptr);
    s2->mark = 0;

    /* running/: the free not run at the destroy, the first synchronize after
     * it has run frees the pointer, whichever stream it is. */
    p = plain_pointer(ctx, 0x7200000);
    at(1, 6, 5);
    EXPECT(mc_free_async(ctx, p, s2) == MC_OK);
    mc__mempool_stream_gone(ctx, s2);
    s2->mark = 0;
    mc__mempool_synchronized(ctx, s1);
    EXPECT(mc__alloc_table_lookup(ctx, p) != nullptr);
    sema[1] = 6;
    mc__mempool_synchronized(ctx, s1);
    EXPECT(mc__alloc_table_lookup(ctx, p) == nullptr);

    /* pool/: a block's free run at the destroy, which releases its chunk. */
    p = async_alloc(ctx, 1, s2);
    pool = device_pool(ctx);
    EXPECT(p != nullptr && get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == MIB(32));
    at(1, 7, 7);
    EXPECT(mc_free_async(ctx, p, s2) == MC_OK);
    mc__mempool_stream_gone(ctx, s2);
    s2->mark = 0;
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == 0);

    /* pool-running/: not run at the destroy, the block stays out of other
     * streams' reach (opportunistic reuse off) until it has run, then is
     * theirs, and its chunk goes at the next synchronize. */
    set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 0);
    p = async_alloc(ctx, 1, s2);
    at(1, 9, 8);
    EXPECT(mc_free_async(ctx, p, s2) == MC_OK);
    mc__mempool_stream_gone(ctx, s2);
    s2->mark = 0;
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == MIB(32));
    q = async_alloc(ctx, 1, s1);
    EXPECT(q != nullptr && q != p);
    EXPECT(mc_free_async(ctx, q, s1) == MC_OK);
    mc__mempool_synchronized(ctx, s1);
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == MIB(32));
    sema[1] = 9;
    q = async_alloc(ctx, 1, s1);
    EXPECT(q == p);
    EXPECT(mc_free_async(ctx, q, s1) == MC_OK);
    mc__mempool_synchronized(ctx, s1);
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == 0);

    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    free(ctx->allocs);
    free(ctx);
}

/* A peer granted READWRITE: each chunk the pool has is mapped for it, a new
 * chunk for the pool's GPU and then the peer, and NONE unmaps them and drops
 * the link, as libcuda does (probes/memory/mem_pool_peer). */
static void test_peer(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_mem_pool_props_t props = {};
    mc_mem_pool_t *pool = pool_create(ctx, &props);
    mc_mem_access_desc_t rw = {{MC_MEM_LOCATION_TYPE_DEVICE, 1}, MC_POINTER_ACCESS_READWRITE};
    mc_mem_access_desc_t none = {{MC_MEM_LOCATION_TYPE_DEVICE, 1}, MC_POINTER_ACCESS_NONE};
    mc_mem_access_desc_t rw_then_none[] = {rw, none};
    mc_mem_location_t peer = {MC_MEM_LOCATION_TYPE_DEVICE, 1};
    uint32_t flags = 0;

    pool_alloc(pool, MIB(1), &streams[0]);
    gpu_trace[0] = 0;
    peer_links = 0;
    peer_unlinks = 0;
    EXPECT(mc_mem_pool_set_access(pool, &rw, 1) == MC_OK && peer_links == 1);
    EXPECT(strcmp(gpu_trace, "m1 ") == 0);
    EXPECT(mc_mem_pool_set_access(pool, &rw, 1) == MC_OK && peer_links == 1);
    EXPECT(mc_mem_pool_get_access(pool, &peer, &flags) == MC_OK &&
           flags == MC_POINTER_ACCESS_READWRITE);

    gpu_trace[0] = 0;
    pool_alloc(pool, MIB(64), &streams[0]);
    EXPECT(strcmp(gpu_trace, "m0 m1 m0 m1 ") == 0);

    gpu_trace[0] = 0;
    EXPECT(mc_mem_pool_set_access(pool, &none, 1) == MC_OK && peer_unlinks == 1);
    EXPECT(strcmp(gpu_trace, "u1 u1 u1 ") == 0);
    EXPECT(mc_mem_pool_get_access(pool, &peer, &flags) == MC_OK && flags == MC_POINTER_ACCESS_NONE);

    /* The same device twice applies in order, and its NONE leaves none. */
    EXPECT(mc_mem_pool_set_access(pool, rw_then_none, 2) == MC_OK && peer_links == 2 &&
           peer_unlinks == 2);

    /* A pool still granted at teardown drops its link with its range. */
    EXPECT(mc_mem_pool_set_access(pool, &rw, 1) == MC_OK && peer_links == 3);
    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    EXPECT(peer_unlinks == 3);
    free(ctx->allocs);
    free(ctx);
}

/* A pool that cannot grow gives another stream's pending free at once, that
 * stream's next work waiting for the free, as libcuda's did
 * (probes/memory/mem_pool_track, internal/). */
static void test_internal(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_stream_t *e = &streams[0];
    mc_stream_t *f = &streams[1];
    mc_mem_pool_props_t one_chunk = {.max_size = MIB(32)};
    mc_mem_pool_t *pool = pool_create(ctx, &one_chunk);
    uint32_t *pb = calloc(MC_PB_SIZE / sizeof(uint32_t), sizeof(uint32_t));
    uint32_t *seg = pb; /* payload 1 opens the ring */
    uint32_t payload = 0;
    void *p;

    set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 0);
    set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES, 0);
    p = pool_alloc(pool, MIB(32), e);
    at(0, 7, 3);
    at(1, 0, 0);
    EXPECT(p != nullptr && mc_free_async(ctx, p, e) == MC_OK);
    EXPECT(pool_alloc(pool, MIB(32), f) == nullptr && f->n_owed == 0);

    set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES, 1);
    EXPECT(pool_alloc(pool, MIB(32), f) == p && f->n_owed == 1);

    /* f's next submission first acquires e's semaphore at the free's point. */
    chans[0].sema_gpu_va = 0x4000;
    chans[1].pb_cpu = pb;
    EXPECT(mc__stream_begin(f, f->gr, &payload) > seg + 3 && payload == 1);
    EXPECT(seg[1] == 0x4000 && seg[2] == 0 && seg[3] == 7 && f->n_owed == 0);

    chans[1].pb_cpu = nullptr;
    free(pb);
    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    free(ctx->allocs);
    free(ctx);
}

/* Created and imported pools, as libcuda's were (probes/memory/mem_pool). */
static void test_created(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_stream_t *s1 = &streams[0];
    mc_mem_pool_t *dev = device_pool(ctx);
    mc_mem_pool_props_t small = {.handle_types = MC_MEM_HANDLE_NONE, .max_size = MIB(64)};
    mc_mem_pool_props_t full = {.handle_types = MC_MEM_HANDLE_POSIX_FD};
    mc_mem_pool_t *pool;
    mc_mem_pool_t *big;
    mc_mem_pool_t *imp;
    mc_mem_pool_ptr_export_t d;
    NvU64 imp_base;
    void *a;
    void *b;
    void *q[2];
    int n[5];
    int fd;

    /* A small range fits at the end of the device pool's reservation; a
     * full one takes a new reservation after it. */
    n[0] = reserves;
    pool = pool_create(ctx, &small);
    EXPECT(pool != nullptr && reserves == n[0]);
    EXPECT(range_base == BASE + 0x756000000ULL && range_size == MIB(128));
    big = pool_create(ctx, &full);
    EXPECT(big != nullptr && reserves == n[0] + 1 && last_hint == BASE + 0x760000000ULL);
    EXPECT(range_base == last_hint && range_size == 0x756000000ULL);
    {
        /* The newest reservation first: the device pool's has 32 MiB after
         * the small range, this range goes after big.  16 MiB rounds up to a
         * chunk, so the range is 64 MiB (probes/memory/mem_pool_edges). */
        mc_mem_pool_props_t tiny = {.max_size = MIB(16)};
        mc_mem_pool_t *t = pool_create(ctx, &tiny);

        EXPECT(t != nullptr && reserves == n[0] + 1);
        EXPECT(range_base == BASE + 0x760000000ULL + 0x756000000ULL && range_size == MIB(64));
        EXPECT(get64(t, MC_MEM_POOL_ATTR_MAX_POOL_SIZE) == MIB(32)); /* rounded to a chunk */
        n[1] = releases;
        EXPECT(mc_mem_pool_destroy(t) == MC_OK && releases == n[1]);
    }

    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == 0);
    /* The identity attributes, as libcuda's read on the A2 (memory/mem_claims_pool, fields). */
    EXPECT(get_int(pool, MC_MEM_POOL_ATTR_ALLOCATION_TYPE) == 1);
    EXPECT(get_int(pool, MC_MEM_POOL_ATTR_EXPORT_HANDLE_TYPES) == 0);
    EXPECT(get_int(pool, MC_MEM_POOL_ATTR_LOCATION_ID) == ctx->ordinal);
    EXPECT(get_int(pool, MC_MEM_POOL_ATTR_LOCATION_TYPE) == 1);
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_MAX_POOL_SIZE) == MIB(64));
    EXPECT(get_int(pool, MC_MEM_POOL_ATTR_HW_DECOMPRESS_ENABLED) == 0);
    {
        mc_mem_location_t own = {MC_MEM_LOCATION_TYPE_DEVICE, 0};
        mc_mem_location_t peer = {MC_MEM_LOCATION_TYPE_DEVICE, 1};
        mc_mem_location_t host = {MC_MEM_LOCATION_TYPE_HOST, 0};
        mc_mem_location_t dev7 = {MC_MEM_LOCATION_TYPE_DEVICE, 7};
        uint32_t flags = 0xa5;

        EXPECT(mc_mem_pool_get_access(pool, &own, &flags) == MC_OK &&
               flags == MC_POINTER_ACCESS_READWRITE);
        EXPECT(mc_mem_pool_get_access(pool, &peer, &flags) == MC_OK &&
               flags == MC_POINTER_ACCESS_NONE);
        EXPECT(mc_mem_pool_get_access(pool, &host, &flags) == MC_OK &&
               flags == MC_POINTER_ACCESS_NONE);
        flags = 0xa5;
        EXPECT(mc_mem_pool_get_access(pool, &dev7, &flags) == MC_EINVAL && flags == 0xa5);
        EXPECT(mc_mem_pool_get_access(nullptr, &own, &flags) == MC_EINVAL && flags == 0xa5);
        EXPECT(mc_mem_pool_get_access(pool, nullptr, &flags) == MC_EINVAL);
        EXPECT(mc_mem_pool_get_access(pool, &own, nullptr) == MC_EINVAL);
    }

    /* Refusals, each checked before any descriptor applies (mem_pool_peer). */
    {
        mc_mem_access_desc_t own_none = {{MC_MEM_LOCATION_TYPE_DEVICE, 0}, MC_POINTER_ACCESS_NONE};
        mc_mem_access_desc_t own_read = {{MC_MEM_LOCATION_TYPE_DEVICE, 0}, MC_POINTER_ACCESS_READ};
        mc_mem_access_desc_t own_2 = {{MC_MEM_LOCATION_TYPE_DEVICE, 0}, 2};
        mc_mem_access_desc_t host_rw = {{MC_MEM_LOCATION_TYPE_HOST, 0},
                                        MC_POINTER_ACCESS_READWRITE};
        mc_mem_access_desc_t dev7_rw = {{MC_MEM_LOCATION_TYPE_DEVICE, 7},
                                        MC_POINTER_ACCESS_READWRITE};
        mc_mem_access_desc_t peer_rw_then_read[] = {
            {{MC_MEM_LOCATION_TYPE_DEVICE, 1}, MC_POINTER_ACCESS_READWRITE}, own_read};

        EXPECT(mc_mem_pool_set_access(pool, nullptr, 0) == MC_OK);
        EXPECT(mc_mem_pool_set_access(pool, nullptr, 1) == MC_EINVAL);
        EXPECT(mc_mem_pool_set_access(pool, &own_none, 1) == MC_EDEVICE);
        EXPECT(mc_mem_pool_set_access(pool, &own_read, 1) == MC_EUNSUPPORTED);
        EXPECT(mc_mem_pool_set_access(pool, &own_2, 1) == MC_EINVAL);
        EXPECT(mc_mem_pool_set_access(pool, &host_rw, 1) == MC_EUNSUPPORTED);
        EXPECT(mc_mem_pool_set_access(pool, &dev7_rw, 1) == MC_EDEVICE);
        EXPECT(mc_mem_pool_set_access(pool, peer_rw_then_read, 2) == MC_EUNSUPPORTED &&
               peer_links == 0);
    }

    /* max_size: the chunk that fits is made, then freed with the request. */
    a = pool_alloc(pool, MIB(1), s1);
    EXPECT(addr(a) == BASE + 0x756000000ULL);
    n[0] = allocs;
    n[1] = frees;
    EXPECT(pool_alloc(pool, MIB(64), s1) == nullptr);
    EXPECT(allocs == n[0] + 1 && frees == n[1] + 1);
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == MIB(32));

    /* mc_malloc_async follows the current pool. */
    EXPECT(current_pool(ctx) == dev);
    EXPECT(mc_mem_pool_set_current(ctx, big) == MC_OK && current_pool(ctx) == big);
    b = async_alloc(ctx, 1, s1);
    EXPECT(addr(b) == BASE + 0x760000000ULL);

    /* Destroyed while live: no call, and the device's pool is current
     * again; the pool goes, its reservation with it, at the synchronize
     * after its last free has run. */
    n[0] = unmaps;
    n[1] = frees;
    n[2] = range_frees;
    n[3] = releases;
    EXPECT(mc_mem_pool_destroy(big) == MC_OK);
    EXPECT(unmaps == n[0] && frees == n[1] && range_frees == n[2]);
    EXPECT(current_pool(ctx) == dev && pool_alloc(big, 1, s1) == nullptr);
    EXPECT(mc_mem_pool_destroy(dev) == MC_EINVAL);
    at(0, 7, 7);
    EXPECT(mc_free_async(ctx, b, s1) == MC_OK);
    mc__mempool_synchronized(ctx, s1);
    EXPECT(unmaps == n[0] + 1 && frees == n[1] + 1 && last_free_parent == 0x22);
    EXPECT(range_frees == n[2] + 1 && releases == n[3] + 1);

    /* Import: the range from the slot count; a pointer's chunk imported and
     * mapped at its offset once; data of another pool refused. */
    fd = open("/dev/null", O_RDONLY);
    imp = pool_import(ctx, fd);
    EXPECT(imp != nullptr && range_size == 939 * MIB(32));
    imp_base = range_base;
    EXPECT(pool_import(ctx, fd) == imp && range_base == imp_base); /* the same pool */
    EXPECT(pool_alloc(imp, 1, s1) == nullptr);
    d = share(EXPORTER_UID, MIB(33), MIB(1));
    q[0] = import_pointer(imp, &d);
    EXPECT(addr(q[0]) == imp_base + MIB(33) && imports == 1 && last_import_index == 1);
    EXPECT(last_map == imp_base + MIB(32));
    d = share(EXPORTER_UID, MIB(34), MIB(1));
    q[1] = import_pointer(imp, &d);
    EXPECT(addr(q[1]) == imp_base + MIB(34) && imports == 1);

    d = share(EXPORTER_UID + 1, 0, MIB(1));
    EXPECT(import_pointer(imp, &d) == nullptr);
    d = share(EXPORTER_UID, 0, MIB(1));
    memcpy(d.reserved + sizeof(uint64_t), &(uint64_t){4},
           sizeof(uint64_t)); /* another pool's serial */
    EXPECT(import_pointer(imp, &d) == nullptr);
    /* A size of 0: refused while the same pointer's import stands, not
     * supported in a chunk no import holds, else a pointer whose free fails. */
    d = share(EXPORTER_UID, MIB(33), 0);
    EXPECT(mc_mem_pool_import_pointer(imp, &d, &a) == MC_EILLEGAL_STATE && a == nullptr);
    d = share(EXPORTER_UID, MIB(96), 0);
    EXPECT(mc_mem_pool_import_pointer(imp, &d, &a) == MC_EUNSUPPORTED && a == nullptr);
    d = share(EXPORTER_UID, MIB(35), 0);
    n[0] = imports;
    EXPECT(mc_mem_pool_import_pointer(imp, &d, &a) == MC_OK && addr(a) == imp_base + MIB(35));
    EXPECT(imports == n[0] && mc_free_async(ctx, a, s1) == MC_EINVAL &&
           mc_free_async(ctx, a, s1) == MC_EINVAL);
    EXPECT(get64(imp, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == MIB(32));

    /* Freed and synchronized: the imported chunk goes, under the client. */
    n[0] = unmaps;
    n[1] = frees;
    EXPECT(mc_free_async(ctx, q[0], s1) == MC_OK && mc_free_async(ctx, q[1], s1) == MC_OK);
    mc__mempool_synchronized(ctx, s1);
    EXPECT(unmaps == n[0] + 1 && frees == n[1] + 1 && last_free_parent == 0x11);
    {
        /* Over two chunks not imported yet: both in one call. */
        void *two;

        d = share(EXPORTER_UID, MIB(80), MIB(32));
        two = import_pointer(imp, &d);
        EXPECT(addr(two) == imp_base + MIB(80) && imports == 2);
        EXPECT(last_import_index == 2 && last_import_count == 2);
        EXPECT(mc_free_async(ctx, two, s1) == MC_OK);
        mc__mempool_synchronized(ctx, s1);
        EXPECT(unmaps == n[0] + 3 && frees == n[1] + 3);
    }

    {
        /* As libcuda imports a pointer whose chunks it partly holds
         * (probes/memory/mem_pool_edges): the whole span in one call, the
         * chunk held already checked and its new handle freed; nothing for
         * a pointer in one held chunk, or for a span imported before. */
        void *one;
        void *span;

        d = share(EXPORTER_UID, MIB(100), MIB(1));
        one = import_pointer(imp, &d);
        EXPECT(one != nullptr && imports == 3 && last_import_index == 3 && last_import_count == 1);
        n[3] = frees;
        d = share(EXPORTER_UID, MIB(112), MIB(32));
        span = import_pointer(imp, &d);
        EXPECT(span != nullptr && imports == 4 && last_import_index == 3 && last_import_count == 2);
        EXPECT(dup_checks == 1 && frees == n[3] + 1 && last_free_parent == 0x11);
        EXPECT(last_map == imp_base + MIB(128));
        EXPECT(mc_free_async(ctx, span, s1) == MC_OK);
        span = import_pointer(imp, &d);
        EXPECT(span != nullptr && imports == 4);
        EXPECT(mc_free_async(ctx, one, s1) == MC_OK);
        d = share(EXPORTER_UID, MIB(130), MIB(1));
        one = import_pointer(imp, &d);
        EXPECT(one != nullptr && imports == 4 && dup_checks == 1);
        EXPECT(mc_free_async(ctx, one, s1) == MC_OK && mc_free_async(ctx, span, s1) == MC_OK);
        mc__mempool_synchronized(ctx, s1);
    }

    {
        /* A held imported pointer keeps the pool (memory/mem_claims_pool). */
        void *held;

        d = share(EXPORTER_UID, MIB(100), MIB(1));
        held = import_pointer(imp, &d);
        EXPECT(held != nullptr && mc_mem_pool_destroy(imp) == MC_EINVAL);
        EXPECT(mc_free_async(ctx, held, s1) == MC_OK);
        mc__mempool_synchronized(ctx, s1);
    }

    n[2] = range_frees;
    EXPECT(mc_mem_pool_destroy(imp) == MC_OK && range_frees == n[2] + 1);
    /* The size-0 import went with its pool: no dangling pool to free through. */
    EXPECT(mc_free_async(ctx, a, s1) == MC_EINVAL && mc_free(ctx, a) == MC_EINVAL);
    close(fd);

    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    EXPECT(ctx->mempool == nullptr && ctx->mempools == nullptr &&
           ctx->mempool_reservations == nullptr);
    free(ctx->allocs);
    free(ctx);
}

/* The statuses the calls report: bad arguments are MC_EINVAL, a pool that
 * cannot hold a request is MC_EALLOC, and each out parameter is NULL after a
 * failure. */
static void test_status(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_mem_pool_t *pool = nullptr;
    void *p = &pool;

    EXPECT(mc_device_mem_pool(ctx, &pool) == MC_OK && pool != nullptr);
    EXPECT(mc_device_mem_pool(ctx, nullptr) == MC_EINVAL);
    EXPECT(mc_device_mem_pool(nullptr, &pool) == MC_ECONTEXT);
    EXPECT(mc_mem_pool_current(nullptr, &pool) == MC_ECONTEXT);
    EXPECT(mc_mem_pool_current(ctx, &pool) == MC_OK && pool != nullptr);
    /* With no context, a stream call takes its stream's, and the pool its own. */
    EXPECT(mc_malloc_async(nullptr, 0, &streams[0], &p) == MC_OK && p == nullptr);
    EXPECT(mc_malloc_async(nullptr, 1, nullptr, &p) == MC_ECONTEXT);
    EXPECT(mc_mem_pool_set_current(nullptr, pool) == MC_OK);
    EXPECT(mc_malloc_async(ctx, 0, &streams[0], &p) == MC_OK && p == nullptr);
    EXPECT(mc_malloc_async(ctx, 1, &streams[0], nullptr) == MC_EINVAL);
    EXPECT(mc_malloc_async(ctx, 1, &streams[0], &p) == MC_OK && p != nullptr);
    EXPECT(mc_malloc_from_pool_async(nullptr, 1, &streams[0], &p) == MC_EINVAL && p == nullptr);
    EXPECT(mc_malloc_from_pool_async(ctx->mempool, ctx->mempool->size + 1, &streams[0], &p) ==
               MC_EALLOC &&
           p == nullptr);
    EXPECT(mc_mem_pool_create(ctx, nullptr, &pool) == MC_EINVAL && pool == nullptr);
    EXPECT(mc_mem_pool_import(ctx, -1, 0, &pool) == MC_EINVAL && pool == nullptr);
    /* The reserved flags argument must be 0; the descriptor is not looked at. */
    EXPECT(mc_mem_pool_import(ctx, -1, 1, &pool) == MC_EINVAL && pool == nullptr);
    EXPECT(mc_mem_pool_import_pointer(nullptr, nullptr, &p) == MC_EINVAL && p == nullptr);

    /* As cuMemFree, cuEventDestroy and cuCtxDestroy (memory/mem_edges,
     * stream/event, init/ctx_create). */
    EXPECT(mc_free(ctx, nullptr) == MC_OK);
    EXPECT(mc_free(nullptr, &pool) == MC_EINVAL);
    EXPECT(mc_free(ctx, &pool) == MC_EINVAL);
    EXPECT(mc_event_destroy(ctx, nullptr) == MC_EHANDLE);
    EXPECT(mc_fini(nullptr) == MC_EINVAL);
    free(ctx);
}

int main(void) {
    mc_ctx_t *ctx = make_ctx();
    mc_stream_t *s1 = &streams[0];
    mc_stream_t *s2 = &streams[1];
    mc_mem_pool_t *pool = device_pool(ctx);
    mc_event_t ev = {.ctx = ctx};
    void *p[4];
    void *q;
    int v = -1;

    EXPECT(pool != nullptr && device_pool(ctx) == pool);
    EXPECT(reserve_size == 0x760000000ULL && range_size == 0x756000000ULL);
    EXPECT(mc_mem_pool_get_attribute(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, &v) ==
               MC_OK &&
           v == 1);
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD) == 0);

    /* Placement: 512-byte first fit, one chunk for the first. */
    p[0] = async_alloc(ctx, 1, s1);
    p[1] = async_alloc(ctx, 1, s1);
    p[2] = async_alloc(ctx, 65537, s1);
    EXPECT(addr(p[0]) == BASE && addr(p[1]) == BASE + 0x200 && addr(p[2]) == BASE + 0x400);
    EXPECT(allocs == 1 && maps == 1 && last_map == BASE);
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_USED_MEM_CURRENT) == 65539);
    EXPECT(async_alloc(ctx, 0, s1) == nullptr);

    /* Growth: what the free run at the end lacks, in chunks; it spans them. */
    p[3] = async_alloc(ctx, MIB(40), s1);
    EXPECT(addr(p[3]) == BASE + 0x10600 && allocs == 2 && last_map == BASE + MIB(32));
    {
        /* Each byte reads its own chunk's block id (probes/memory/mem_pool_more). */
        uint64_t first = 0;
        uint64_t last = 0;

        EXPECT(mc_pointer_get_attribute(ctx, p[3], MC_POINTER_ATTR_MEMORY_BLOCK_ID, &first) ==
               MC_OK);
        EXPECT(mc_pointer_get_attribute(ctx, (char *)p[3] + MIB(40) - 1,
                                        MC_POINTER_ATTR_MEMORY_BLOCK_ID, &last) == MC_OK);
        EXPECT(first != 0 && last != 0 && first != last);
    }

    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == MIB(64));

    /* Same stream: at once, while the free has not run. */
    at(0, 5, 4);
    EXPECT(mc_free_async(ctx, p[2], s1) == MC_OK);
    q = async_alloc(ctx, 1000, s1);
    EXPECT(q == p[2]);
    EXPECT(mc_free_async(ctx, q, s1) == MC_OK);
    EXPECT(mc_free_async(ctx, q, s1) == MC_EINVAL);
    EXPECT(mc_free_async(ctx, (void *)0x1000, s1) == MC_EINVAL);

    /* Another stream: not while the free is pending; at once with an event
     * after it; opportunistically once it has run. */
    q = async_alloc(ctx, 1000, s2); /* held, so s2 has no free of its own */
    EXPECT(q != p[2]);
    set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 0);
    sema[0] = 5;
    ev.at = (mc_point_t){s1->gr, 5};
    EXPECT(mc_stream_wait_event(ctx, s2, &ev) == MC_OK); /* retired: no GPU work */
    {
        void *r = async_alloc(ctx, 1000, s2);

        EXPECT(r == p[2]);
        EXPECT(mc_free_async(ctx, r, s2) == MC_OK);
    }

    EXPECT(mc_free_async(ctx, q, s2) == MC_OK);
    set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 1);
    at(1, 9, 9);
    q = async_alloc(ctx, 1000, s1); /* the rest of s1's own free comes first */
    EXPECT(addr(q) == addr(p[2]) + 0x400);
    EXPECT(mc_free_async(ctx, q, s1) == MC_OK);

    /* Release at synchronize: free chunks at the end, down to the threshold;
     * a chunk still in use stays. */
    at(0, 6, 5);
    for (int i = 0; i < 4; i++) {
        if (i != 2) {
            EXPECT(mc_free_async(ctx, p[i], s1) == MC_OK);
        }
    }

    /* Another stream's synchronize, then a trim with the frees run: libcuda
     * keeps their chunks until their own stream is synchronized. */
    mc__mempool_synchronized(ctx, s2);
    EXPECT(unmaps == 0);
    sema[0] = 6;
    EXPECT(mc_mem_pool_trim_to(pool, 0) == MC_OK && unmaps == 0);
    {
        uint64_t keep = UINT64_MAX;

        EXPECT(mc_mem_pool_set_attribute(pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD, &keep) == MC_OK);
        mc__mempool_synchronized(ctx, s1);
        EXPECT(unmaps == 0);
        EXPECT(mc_mem_pool_trim_to(pool, MIB(1)) == MC_OK);
        EXPECT(unmaps == 1 && frees == 1);
        keep = 0;
        EXPECT(mc_mem_pool_set_attribute(pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD, &keep) == MC_OK);
    }

    mc__mempool_synchronized(ctx, s1);
    EXPECT(unmaps == 2 && frees == 2);
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT) == 0);
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_HIGH) == MIB(64));
    EXPECT(get64(pool, MC_MEM_POOL_ATTR_USED_MEM_CURRENT) == 0);

    /* After a release the pool starts again from its base. */
    q = async_alloc(ctx, 1, s1);
    EXPECT(addr(q) == BASE && allocs == 3);

    mc__mempool_fini(ctx);
    mc__mempool_marks_fini(ctx);
    EXPECT(frees == 3 && ctx->mempool == nullptr);
    free(ctx->allocs);
    free(ctx);
    test_created();
    test_marks();
    test_own_first();
    test_destroy_frees();
    test_peer();
    test_internal();
    test_reservations();
    test_status();

    if (failures != 0) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    puts("mc_mempool_test: ok");
    return 0;
}
