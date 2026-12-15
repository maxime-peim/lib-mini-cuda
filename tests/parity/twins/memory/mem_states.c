/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_states.c — libcuda-research's probes/memory/mem_states.c against libmc:
 * every memory function libmc maps (mc/api.tsv), in each state the probe
 * calls it in.
 *
 *   pre_init  before mc_driver_init, with a NULL context
 *   null_out  a context, valid arguments, NULL for the output pointer
 *   no_ctx    a NULL context and the objects of a live one: libcuda's
 *             "no current context" (the NULL-context rule, multi-GPU
 *             sharing decisions)
 *   deinit    from an atexit handler registered before mc_driver_init
 *
 * cuMemBatchDecompressAsync and cuMemGetDefaultMemPool have no libmc
 * counterpart and show as missing.  The table below was written by a
 * one-off script; edit it as code.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

struct env {
    mc_ctx_t *ctx; /* NULL in pre_init and no_ctx */
    mc_mem_location_t loc;
    mc_stream_t *stream;
    mc_mem_pool_t *pool;
    void *dev;
    void *managed;
    void *pool_ptr;
    void *host;
    void *victim_dev;
    void *victim_async;
    void *victim_host;
    void *victim_reg;
    mc_mem_pool_t *victim_pool;
};

struct call {
    const char *pre_init;
    const char *no_ctx;
    const char *null_out;                            /* nullptr for a function without an output */
    const char *deinit;
    mc_status_t (*fn)(struct env *e, bool null_out); /* nullptr: libmc has no such function */
};

#define O(x) (null_out ? nullptr : &(x))

static void *page(void) {
    return aligned_alloc(4096, 4096);
}

static mc_status_t call_cuMemAdvise(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_mem_advise(e->ctx, (void *)e->managed, 4096, MC_MEM_ADVISE_SET_READ_MOSTLY, e->loc);
}

static mc_status_t call_cuMemAlloc(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *p;
    return mc_malloc_device(e->ctx, 4096, O(p));
}

static mc_status_t call_cuMemAllocAsync(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *p;
    return mc_malloc_async(e->ctx, 4096, e->stream, O(p));
}

static mc_status_t call_cuMemAllocFromPoolAsync(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *p;
    return mc_malloc_from_pool_async(e->pool, 4096, e->stream, O(p));
}

static mc_status_t call_cuMemAllocHost(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *h;
    return mc_malloc_host(e->ctx, 4096, O(h));
}

static mc_status_t call_cuMemAllocManaged(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *p;
    return mc_malloc_managed(e->ctx, 4096, O(p));
}

static mc_status_t call_cuMemAllocPitch(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *p;
    size_t pitch;
    return mc_malloc_pitch(e->ctx, 64, 4, 4, &pitch, O(p));
}

static mc_status_t call_cuMemDiscardAndPrefetchBatchAsync(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    const void *ptrs[] = {e->managed};
    size_t sizes[] = {4096};
    size_t idx[1] = {};
    return mc_mem_discard_and_prefetch_batch(e->ctx, ptrs, sizes, 1, &e->loc, idx, 1, 0, e->stream);
}

static mc_status_t call_cuMemDiscardBatchAsync(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    const void *ptrs[] = {e->managed};
    size_t sizes[] = {4096};
    return mc_mem_discard_batch(e->ctx, ptrs, sizes, 1, 0, e->stream);
}

static mc_status_t call_cuMemFree(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_free(e->ctx, e->victim_dev);
}

static mc_status_t call_cuMemFreeAsync(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_free_async(e->ctx, e->victim_async, e->stream);
}

static mc_status_t call_cuMemFreeHost(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_free(e->ctx, e->victim_host);
}

static mc_status_t call_cuMemGetAddressRange(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *base;
    size_t size;
    return mc_mem_get_address_range(e->ctx, e->dev, O(base), &size);
}

static mc_status_t call_cuMemGetInfo(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    size_t free_bytes;
    size_t total;
    return mc_mem_get_info(e->ctx, O(free_bytes), &total);
}

static mc_status_t call_cuMemGetDefaultMemPool(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    mc_mem_pool_t *pool;
    return mc_device_mem_pool(e->ctx, O(pool));
}

static mc_status_t call_cuMemGetMemPool(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    mc_mem_pool_t *pool;
    return mc_mem_pool_current(e->ctx, O(pool));
}

static mc_status_t call_cuMemHostAlloc(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *h;
    return mc_malloc_host_wc(e->ctx, 4096, O(h));
}

static mc_status_t call_cuMemHostGetDevicePointer(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    uint64_t va;
    return mc_gpu_va(e->ctx, e->host, 0, O(va));
}

static mc_status_t call_cuMemHostGetFlags(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    unsigned flags;
    return mc_host_get_flags(e->ctx, e->host, O(flags));
}

static mc_status_t call_cuMemHostRegister(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_host_register(e->ctx, page(), 4096, 0);
}

static mc_status_t call_cuMemHostUnregister(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_host_unregister(e->ctx, e->victim_reg);
}

static mc_status_t call_cuMemPoolCreate(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    mc_mem_pool_t *pool;
    mc_mem_pool_props_t props = {};
    return mc_mem_pool_create(e->ctx, &props, O(pool));
}

static mc_status_t call_cuMemPoolDestroy(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_mem_pool_destroy(e->victim_pool);
}

static mc_status_t call_cuMemPoolExportPointer(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    mc_mem_pool_ptr_export_t data;
    return mc_mem_pool_export_pointer(e->ctx, e->pool_ptr, O(data));
}

static mc_status_t call_cuMemPoolExportToShareableHandle(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    int fd;
    return mc_mem_pool_export(e->pool, 0, O(fd));
}

static mc_status_t call_cuMemPoolGetAccess(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    uint32_t flags;
    return mc_mem_pool_get_access(e->pool, &e->loc, O(flags));
}

static mc_status_t call_cuMemPoolGetAttribute(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    uint64_t value;
    return mc_mem_pool_get_attribute(e->pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD, O(value));
}

static mc_status_t call_cuMemPoolImportFromShareableHandle(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    mc_mem_pool_t *pool;
    return mc_mem_pool_import(e->ctx, -1, 0, O(pool));
}

static mc_status_t call_cuMemPoolImportPointer(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    void *p;
    mc_mem_pool_ptr_export_t data = {};
    return mc_mem_pool_import_pointer(e->pool, &data, O(p));
}

static mc_status_t call_cuMemPoolSetAccess(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    mc_mem_access_desc_t desc = {.location = e->loc, .flags = MC_POINTER_ACCESS_READWRITE};
    return mc_mem_pool_set_access(e->pool, &desc, 1);
}

static mc_status_t call_cuMemPoolSetAttribute(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    uint64_t value = 0;
    return mc_mem_pool_set_attribute(e->pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD, &value);
}

static mc_status_t call_cuMemPoolTrimTo(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_mem_pool_trim_to(e->pool, 0);
}

static mc_status_t call_cuMemPrefetchAsync(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_mem_prefetch(e->ctx, e->managed, 4096, e->loc, e->stream);
}

static mc_status_t call_cuMemPrefetchBatchAsync(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    const void *ptrs[] = {e->managed};
    size_t sizes[] = {4096};
    size_t idx[1] = {};
    return mc_mem_prefetch_batch(e->ctx, ptrs, sizes, 1, &e->loc, idx, 1, 0, e->stream);
}

static mc_status_t call_cuMemRangeGetAttribute(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    int value;
    return mc_mem_range_get_attribute(e->ctx, O(value), sizeof(value),
                                      MC_MEM_RANGE_ATTR_READ_MOSTLY, e->managed, 4096);
}

static mc_status_t call_cuMemRangeGetAttributes(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    int value;
    void *data[] = {&value};
    size_t sizes[] = {sizeof(value)};
    mc_mem_range_attr_t attrs[] = {MC_MEM_RANGE_ATTR_READ_MOSTLY};
    return mc_mem_range_get_attributes(e->ctx, null_out ? nullptr : data, sizes, attrs, 1,
                                       e->managed, 4096);
}

static mc_status_t call_cuMemSetMemPool(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    return mc_mem_pool_set_current(e->ctx, e->pool);
}

static mc_status_t call_cuPointerGetAttribute(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    uint32_t type;
    return mc_pointer_get_attribute(e->ctx, e->dev, MC_POINTER_ATTR_MEMORY_TYPE, O(type));
}

static mc_status_t call_cuPointerGetAttributes(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    uint32_t type;
    void *data[] = {&type};
    mc_pointer_attr_t attrs[] = {MC_POINTER_ATTR_MEMORY_TYPE};
    return mc_pointer_get_attributes(e->ctx, e->dev, 1, attrs, null_out ? nullptr : data);
}

static mc_status_t call_cuPointerSetAttribute(struct env *e, bool null_out) {
    (void)e;
    (void)null_out;
    uint32_t one = 1;
    return mc_pointer_set_attribute(e->ctx, e->dev, MC_POINTER_ATTR_SYNC_MEMOPS, &one);
}

static const struct call calls[] = {
    {"cuMemAdvise/state/pre_init", "cuMemAdvise/state/no_ctx", nullptr, "cuMemAdvise/state/deinit",
     call_cuMemAdvise},
    {"cuMemAlloc/state/pre_init", "cuMemAlloc/state/no_ctx", "cuMemAlloc/state/null_out",
     "cuMemAlloc/state/deinit", call_cuMemAlloc},
    {"cuMemAllocAsync/state/pre_init", "cuMemAllocAsync/state/no_ctx",
     "cuMemAllocAsync/state/null_out", "cuMemAllocAsync/state/deinit", call_cuMemAllocAsync},
    {"cuMemAllocFromPoolAsync/state/pre_init", "cuMemAllocFromPoolAsync/state/no_ctx",
     "cuMemAllocFromPoolAsync/state/null_out", "cuMemAllocFromPoolAsync/state/deinit",
     call_cuMemAllocFromPoolAsync},
    {"cuMemAllocHost/state/pre_init", "cuMemAllocHost/state/no_ctx",
     "cuMemAllocHost/state/null_out", "cuMemAllocHost/state/deinit", call_cuMemAllocHost},
    {"cuMemAllocManaged/state/pre_init", "cuMemAllocManaged/state/no_ctx",
     "cuMemAllocManaged/state/null_out", "cuMemAllocManaged/state/deinit", call_cuMemAllocManaged},
    {"cuMemAllocPitch/state/pre_init", "cuMemAllocPitch/state/no_ctx",
     "cuMemAllocPitch/state/null_out", "cuMemAllocPitch/state/deinit", call_cuMemAllocPitch},
    {"cuMemBatchDecompressAsync/state/pre_init", "cuMemBatchDecompressAsync/state/no_ctx",
     "cuMemBatchDecompressAsync/state/null_out", "cuMemBatchDecompressAsync/state/deinit", nullptr},
    {"cuMemDiscardAndPrefetchBatchAsync/state/pre_init",
     "cuMemDiscardAndPrefetchBatchAsync/state/no_ctx", nullptr,
     "cuMemDiscardAndPrefetchBatchAsync/state/deinit", call_cuMemDiscardAndPrefetchBatchAsync},
    {"cuMemDiscardBatchAsync/state/pre_init", "cuMemDiscardBatchAsync/state/no_ctx", nullptr,
     "cuMemDiscardBatchAsync/state/deinit", call_cuMemDiscardBatchAsync},
    {"cuMemFree/state/pre_init", "cuMemFree/state/no_ctx", nullptr, "cuMemFree/state/deinit",
     call_cuMemFree},
    {"cuMemFreeAsync/state/pre_init", "cuMemFreeAsync/state/no_ctx", nullptr,
     "cuMemFreeAsync/state/deinit", call_cuMemFreeAsync},
    {"cuMemFreeHost/state/pre_init", "cuMemFreeHost/state/no_ctx", nullptr,
     "cuMemFreeHost/state/deinit", call_cuMemFreeHost},
    {"cuMemGetAddressRange/state/pre_init", "cuMemGetAddressRange/state/no_ctx",
     "cuMemGetAddressRange/state/null_out", "cuMemGetAddressRange/state/deinit",
     call_cuMemGetAddressRange},
    {"cuMemGetDefaultMemPool/state/pre_init", "cuMemGetDefaultMemPool/state/no_ctx",
     "cuMemGetDefaultMemPool/state/null_out", "cuMemGetDefaultMemPool/state/deinit",
     call_cuMemGetDefaultMemPool},
    {"cuMemGetInfo/state/pre_init", "cuMemGetInfo/state/no_ctx", "cuMemGetInfo/state/null_out",
     "cuMemGetInfo/state/deinit", call_cuMemGetInfo},
    {"cuMemGetMemPool/state/pre_init", "cuMemGetMemPool/state/no_ctx",
     "cuMemGetMemPool/state/null_out", "cuMemGetMemPool/state/deinit", call_cuMemGetMemPool},
    {"cuMemHostAlloc/state/pre_init", "cuMemHostAlloc/state/no_ctx",
     "cuMemHostAlloc/state/null_out", "cuMemHostAlloc/state/deinit", call_cuMemHostAlloc},
    {"cuMemHostGetDevicePointer/state/pre_init", "cuMemHostGetDevicePointer/state/no_ctx",
     "cuMemHostGetDevicePointer/state/null_out", "cuMemHostGetDevicePointer/state/deinit",
     call_cuMemHostGetDevicePointer},
    {"cuMemHostGetFlags/state/pre_init", "cuMemHostGetFlags/state/no_ctx",
     "cuMemHostGetFlags/state/null_out", "cuMemHostGetFlags/state/deinit", call_cuMemHostGetFlags},
    {"cuMemHostRegister/state/pre_init", "cuMemHostRegister/state/no_ctx", nullptr,
     "cuMemHostRegister/state/deinit", call_cuMemHostRegister},
    {"cuMemHostUnregister/state/pre_init", "cuMemHostUnregister/state/no_ctx", nullptr,
     "cuMemHostUnregister/state/deinit", call_cuMemHostUnregister},
    {"cuMemPoolCreate/state/pre_init", "cuMemPoolCreate/state/no_ctx",
     "cuMemPoolCreate/state/null_out", "cuMemPoolCreate/state/deinit", call_cuMemPoolCreate},
    {"cuMemPoolDestroy/state/pre_init", "cuMemPoolDestroy/state/no_ctx", nullptr,
     "cuMemPoolDestroy/state/deinit", call_cuMemPoolDestroy},
    {"cuMemPoolExportPointer/state/pre_init", "cuMemPoolExportPointer/state/no_ctx",
     "cuMemPoolExportPointer/state/null_out", "cuMemPoolExportPointer/state/deinit",
     call_cuMemPoolExportPointer},
    {"cuMemPoolExportToShareableHandle/state/pre_init",
     "cuMemPoolExportToShareableHandle/state/no_ctx",
     "cuMemPoolExportToShareableHandle/state/null_out",
     "cuMemPoolExportToShareableHandle/state/deinit", call_cuMemPoolExportToShareableHandle},
    {"cuMemPoolGetAccess/state/pre_init", "cuMemPoolGetAccess/state/no_ctx",
     "cuMemPoolGetAccess/state/null_out", "cuMemPoolGetAccess/state/deinit",
     call_cuMemPoolGetAccess},
    {"cuMemPoolGetAttribute/state/pre_init", "cuMemPoolGetAttribute/state/no_ctx",
     "cuMemPoolGetAttribute/state/null_out", "cuMemPoolGetAttribute/state/deinit",
     call_cuMemPoolGetAttribute},
    {"cuMemPoolImportFromShareableHandle/state/pre_init",
     "cuMemPoolImportFromShareableHandle/state/no_ctx",
     "cuMemPoolImportFromShareableHandle/state/null_out",
     "cuMemPoolImportFromShareableHandle/state/deinit", call_cuMemPoolImportFromShareableHandle},
    {"cuMemPoolImportPointer/state/pre_init", "cuMemPoolImportPointer/state/no_ctx",
     "cuMemPoolImportPointer/state/null_out", "cuMemPoolImportPointer/state/deinit",
     call_cuMemPoolImportPointer},
    {"cuMemPoolSetAccess/state/pre_init", "cuMemPoolSetAccess/state/no_ctx", nullptr,
     "cuMemPoolSetAccess/state/deinit", call_cuMemPoolSetAccess},
    {"cuMemPoolSetAttribute/state/pre_init", "cuMemPoolSetAttribute/state/no_ctx", nullptr,
     "cuMemPoolSetAttribute/state/deinit", call_cuMemPoolSetAttribute},
    {"cuMemPoolTrimTo/state/pre_init", "cuMemPoolTrimTo/state/no_ctx", nullptr,
     "cuMemPoolTrimTo/state/deinit", call_cuMemPoolTrimTo},
    {"cuMemPrefetchAsync/state/pre_init", "cuMemPrefetchAsync/state/no_ctx", nullptr,
     "cuMemPrefetchAsync/state/deinit", call_cuMemPrefetchAsync},
    {"cuMemPrefetchBatchAsync/state/pre_init", "cuMemPrefetchBatchAsync/state/no_ctx", nullptr,
     "cuMemPrefetchBatchAsync/state/deinit", call_cuMemPrefetchBatchAsync},
    {"cuMemRangeGetAttribute/state/pre_init", "cuMemRangeGetAttribute/state/no_ctx",
     "cuMemRangeGetAttribute/state/null_out", "cuMemRangeGetAttribute/state/deinit",
     call_cuMemRangeGetAttribute},
    {"cuMemRangeGetAttributes/state/pre_init", "cuMemRangeGetAttributes/state/no_ctx",
     "cuMemRangeGetAttributes/state/null_out", "cuMemRangeGetAttributes/state/deinit",
     call_cuMemRangeGetAttributes},
    {"cuMemSetMemPool/state/pre_init", "cuMemSetMemPool/state/no_ctx", nullptr,
     "cuMemSetMemPool/state/deinit", call_cuMemSetMemPool},
    {"cuPointerGetAttribute/state/pre_init", "cuPointerGetAttribute/state/no_ctx",
     "cuPointerGetAttribute/state/null_out", "cuPointerGetAttribute/state/deinit",
     call_cuPointerGetAttribute},
    {"cuPointerGetAttributes/state/pre_init", "cuPointerGetAttributes/state/no_ctx",
     "cuPointerGetAttributes/state/null_out", "cuPointerGetAttributes/state/deinit",
     call_cuPointerGetAttributes},
    {"cuPointerSetAttribute/state/pre_init", "cuPointerSetAttribute/state/no_ctx", nullptr,
     "cuPointerSetAttribute/state/deinit", call_cuPointerSetAttribute},
};

#define NCALLS (sizeof(calls) / sizeof(calls[0]))

static struct env env;
static mc_ctx_t *live;

enum state {
    PRE_INIT,
    NULL_OUT,
    NO_CTX,
    DEINIT
};

static void run(enum state state) {
    for (size_t i = 0; i < NCALLS; i++) {
        const struct call *c = &calls[i];
        const char *label = state == PRE_INIT   ? c->pre_init
                            : state == NULL_OUT ? c->null_out
                            : state == NO_CTX   ? c->no_ctx
                                                : c->deinit;
        mc_status_t rc = MC_OK;

        if (label == nullptr) {
            continue;
        }

        /* A function libmc lacks still runs its section, empty, and prints nothing:
         * cards/memory/cuMemBatchDecompressAsync.md is not at parity. */
        if (c->fn == nullptr) {
            PARITY_SECTION(label) {}
            continue;
        }

        PARITY_SECTION(label) {
            rc = c->fn(&env, state == NULL_OUT);
        }

        /* The probe prints a status by number after libcuda's teardown, where
         * cuGetErrorName names nothing. */
        if (state == DEINIT) {
            PARITY_RESULT(label, "unnamed %d", (int)rc);
        } else {
            PARITY_RESULT(label, "%s", parity_mc_status(rc));
        }
    }
}

static void victims(void) {
    mc_mem_pool_props_t props = {};

    PARITY_CHECK(mc_malloc_device(live, 4096, &env.victim_dev) == MC_OK);
    PARITY_CHECK(mc_malloc_async(live, 4096, env.stream, &env.victim_async) == MC_OK);
    PARITY_CHECK(mc_malloc_host(live, 4096, &env.victim_host) == MC_OK);
    env.victim_reg = page();
    PARITY_CHECK(env.victim_reg != nullptr);
    PARITY_CHECK(mc_host_register(live, env.victim_reg, 4096, 0) == MC_OK);
    PARITY_CHECK(mc_mem_pool_create(live, &props, &env.victim_pool) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(live, env.stream) == MC_OK);
}

static void at_exit(void) {
    env.ctx = live;
    run(DEINIT);
    fflush(stdout);
}

int main(void) {
    mc_mem_pool_props_t props = {};

    env.loc = (mc_mem_location_t){.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};
    env.host = page();
    PARITY_CHECK(atexit(at_exit) == 0);
    run(PRE_INIT);

    PARITY_CHECK(parity_mc_init(&live) == MC_OK);
    env.ctx = live;
    PARITY_CHECK(mc_stream_create(live, &env.stream) == MC_OK);
    PARITY_CHECK(mc_mem_pool_create(live, &props, &env.pool) == MC_OK);
    PARITY_CHECK(mc_malloc_device(live, 1u << 20, &env.dev) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(live, 1u << 20, &env.managed) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(env.pool, 4096, env.stream, &env.pool_ptr) == MC_OK);
    free(env.host);
    PARITY_CHECK(mc_malloc_host(live, 4096, &env.host) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(live, env.stream) == MC_OK);

    run(NULL_OUT);

    victims();
    env.ctx = nullptr;
    run(NO_CTX);

    victims();
    return 0;
}
