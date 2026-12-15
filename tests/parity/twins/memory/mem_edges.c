/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_edges.mc.c — mem_edges.c against libmc.  libmc has no portable
 * registration, so registered-portable registers plainly.
 *
 *   cuMemAllocPitch        ->  mc_malloc_pitch(..., &pitch)
 *   cuMemHostGetFlags      ->  mc_host_get_flags
 *   cuPointerSetAttribute  ->  mc_pointer_set_attribute
 *   cuPointerGetAttribute  ->  mc_pointer_get_attribute
 *   cuMemAllocAsync        ->  mc_malloc_async on the default stream
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define MIB(n) ((size_t)(n) << 20)
#define KIB(n) ((size_t)(n) << 10)

static mc_ctx_t *ctx;

static const struct {
    const char *name;
    size_t width;
    size_t height;
    unsigned elem;
} pitched[] = {
    {"1x1x4", 1, 1, 4},       {"512x1x4", 512, 1, 4},     {"513x1x4", 513, 1, 4},
    {"4097x2x4", 4097, 2, 4}, {"100x10x16", 100, 10, 16}, {"100x10x2", 100, 10, 2},
    {"100x10x1", 100, 10, 1}, {"100x10x32", 100, 10, 32}, {"0x10x4", 0, 10, 4},
    {"100x0x4", 100, 0, 4},   {"65536x2x8", 65536, 2, 8},
};

static void sync_memops(const char *label, const void *p) {
    uint32_t v = 0xa5a5a5a5;
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_pointer_get_attribute(ctx, p, MC_POINTER_ATTR_SYNC_MEMOPS, &v);
    }

    PARITY_RESULT(label, "%s value 0x%x", parity_mc_status(rc), v);
}

static void set_attr(const char *label, mc_pointer_attr_t attr, uint32_t v, const void *p) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_pointer_set_attribute(ctx, p, attr, &v);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static void host_flags(const char *label, const void *p) {
    unsigned flags = 0xa5a5a5a5;
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_host_get_flags(ctx, p, &flags);
    }

    PARITY_RESULT(label, "%s flags 0x%x", parity_mc_status(rc), flags);
}

static void pool_attrs(const char *which, void *p) {
    char label[96];
    mc_status_t rc;
    mc_mem_pool_t *pool = nullptr;
    mc_mem_pool_t *expect = nullptr;
    mc_ctx_t *owner = nullptr;
    void *q;
    unsigned long long buf_p = 0, buf_q = 0, blk_p = 0, blk_q = 0, types = 0;
    unsigned ipc = 9;
    unsigned decompress = 9;

    PARITY_CHECK(mc_pointer_get_attribute(ctx, p, MC_POINTER_ATTR_MEMPOOL_HANDLE, &expect) ==
                 MC_OK);
    rc = mc_malloc_from_pool_async(expect, KIB(4), nullptr, &q);
    PARITY_CHECK(rc == MC_OK && q != nullptr);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, p, MC_POINTER_ATTR_CONTEXT, &owner) == MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, q, MC_POINTER_ATTR_MEMPOOL_HANDLE, &pool) == MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, p, MC_POINTER_ATTR_BUFFER_ID, &buf_p) == MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, q, MC_POINTER_ATTR_BUFFER_ID, &buf_q) == MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, p, MC_POINTER_ATTR_MEMORY_BLOCK_ID, &blk_p) ==
                 MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, q, MC_POINTER_ATTR_MEMORY_BLOCK_ID, &blk_q) ==
                 MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, p, MC_POINTER_ATTR_ALLOWED_HANDLE_TYPES, &types) ==
                 MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, p, MC_POINTER_ATTR_IS_LEGACY_IPC_CAPABLE, &ipc) ==
                 MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(ctx, p, MC_POINTER_ATTR_HW_DECOMPRESS_CAPABLE,
                                          &decompress) == MC_OK);
    snprintf(label, sizeof(label), "cuPointerGetAttribute/pool-attrs/%s", which);
    PARITY_RESULT(label,
                  "context %s, pool %s, handle types 0x%llx, ipc %u, decompress %u, buffer %s, "
                  "block %s",
                  owner == nullptr ? "none" : "set",
                  pool != nullptr && pool == expect ? "the pool" : "other", types, ipc, decompress,
                  buf_p != buf_q ? "distinct" : "shared", blk_p == blk_q ? "shared" : "distinct");
    PARITY_CHECK(mc_free_async(ctx, q, nullptr) == MC_OK);
}

static void free_one(const char *label, void *p) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_free(ctx, p);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

/* mc_free takes every kind of allocation, so alloc-host frees `host` here
 * where libcuda refuses it, and the final mc_free of it is refused instead. */
static void free_edges(void *host, char *unknown) {
    void *p;
    mc_mem_pool_t *pool;
    mc_mem_location_t loc = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};
    uint32_t flags = 0xa5;
    mc_status_t rc;

    free_one("cuMemFree/zero", nullptr);
    free_one("cuMemFree/unknown", unknown);
    free_one("cuMemFree/alloc-host", host);
    PARITY_CHECK(mc_malloc_device(ctx, KIB(64), &p) == MC_OK);
    free_one("cuMemFree/interior", (char *)p + 256);
    free_one("cuMemFree/first", p);
    free_one("cuMemFree/double", p);

    PARITY_CHECK(mc_device_mem_pool(ctx, &pool) == MC_OK);
    PARITY_SECTION("cuMemPoolGetAccess/null-flags") {
        rc = mc_mem_pool_get_access(pool, &loc, nullptr);
    }

    PARITY_RESULT("cuMemPoolGetAccess/null-flags", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemPoolGetAccess/null-pool") {
        rc = mc_mem_pool_get_access(nullptr, &loc, &flags);
    }

    PARITY_RESULT("cuMemPoolGetAccess/null-pool", "%s flags 0x%x", parity_mc_status(rc),
                  (unsigned int)flags);
}

int main(void) {
    mc_status_t rc;
    void *dev_ptr;
    void *managed;
    void *host;
    char *reg_dm;
    char *reg_portable;
    char label[96];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    rc = mc_malloc_device(ctx, MIB(2), &dev_ptr);
    PARITY_CHECK(rc == MC_OK && dev_ptr != nullptr);
    rc = mc_malloc_managed(ctx, MIB(2), &managed);
    PARITY_CHECK(rc == MC_OK && managed != nullptr);
    rc = mc_malloc_host(ctx, KIB(64), &host);
    PARITY_CHECK(rc == MC_OK && host != nullptr);
    reg_dm = aligned_alloc(4096, KIB(64));
    reg_portable = aligned_alloc(4096, KIB(64));
    PARITY_CHECK(reg_dm != nullptr && reg_portable != nullptr);
    PARITY_CHECK(mc_host_register(ctx, reg_dm, KIB(64), MC_HOST_REGISTER_DEVICEMAP) == MC_OK);
    PARITY_CHECK(mc_host_register(ctx, reg_portable, KIB(64), MC_HOST_REGISTER_PORTABLE) == MC_OK);

    for (size_t i = 0; i < sizeof(pitched) / sizeof(pitched[0]); i++) {
        size_t pitch = 0;
        void *p;

        snprintf(label, sizeof(label), "cuMemAllocPitch/%s", pitched[i].name);
        PARITY_SECTION(label) {
            rc = mc_malloc_pitch(ctx, pitched[i].width, pitched[i].height, pitched[i].elem, &pitch,
                                 &p);
        }

        /* A refused pitch rule is MC_EINVAL, which prints as libcuda's invalid-value name. */
        PARITY_RESULT(label, "%s pitch %zu", parity_mc_status(rc), pitch);
        PARITY_CHECK(mc_free(ctx, p) == MC_OK);
    }

    host_flags("cuMemHostGetFlags/alloc-host", host);
    host_flags("cuMemHostGetFlags/alloc-host+100", (char *)host + 100);
    host_flags("cuMemHostGetFlags/registered-devicemap", reg_dm);
    host_flags("cuMemHostGetFlags/registered-portable", reg_portable);
    host_flags("cuMemHostGetFlags/registered+100", reg_dm + 100);
    host_flags("cuMemHostGetFlags/device", dev_ptr);
    host_flags("cuMemHostGetFlags/managed", managed);
    host_flags("cuMemHostGetFlags/unknown", label);

    sync_memops("cuPointerGetAttribute/sync-memops/host/before", host);
    set_attr("cuPointerSetAttribute/sync-memops/host/1", MC_POINTER_ATTR_SYNC_MEMOPS, 1, host);
    sync_memops("cuPointerGetAttribute/sync-memops/host/after-1", host);
    sync_memops("cuPointerGetAttribute/sync-memops/host+100/after-1", (char *)host + 100);
    set_attr("cuPointerSetAttribute/sync-memops/host/0", MC_POINTER_ATTR_SYNC_MEMOPS, 0, host);
    sync_memops("cuPointerGetAttribute/sync-memops/host/after-0", host);

    set_attr("cuPointerSetAttribute/sync-memops/device/0", MC_POINTER_ATTR_SYNC_MEMOPS, 0, dev_ptr);
    sync_memops("cuPointerGetAttribute/sync-memops/device/after-0", dev_ptr);
    set_attr("cuPointerSetAttribute/sync-memops/device+100/1", MC_POINTER_ATTR_SYNC_MEMOPS, 1,
             (char *)dev_ptr + 100);
    sync_memops("cuPointerGetAttribute/sync-memops/device/after-1", dev_ptr);
    set_attr("cuPointerSetAttribute/sync-memops/device/2", MC_POINTER_ATTR_SYNC_MEMOPS, 2, dev_ptr);
    sync_memops("cuPointerGetAttribute/sync-memops/device/after-2", dev_ptr);

    set_attr("cuPointerSetAttribute/sync-memops/managed/0", MC_POINTER_ATTR_SYNC_MEMOPS, 0,
             managed);
    sync_memops("cuPointerGetAttribute/sync-memops/managed/after-0", managed);
    set_attr("cuPointerSetAttribute/sync-memops/registered/1", MC_POINTER_ATTR_SYNC_MEMOPS, 1,
             reg_dm);
    sync_memops("cuPointerGetAttribute/sync-memops/registered/after-1", reg_dm);
    {
        void *pooled = nullptr;

        PARITY_CHECK(mc_malloc_async(ctx, KIB(4), nullptr, &pooled) == MC_OK);
        sync_memops("cuPointerGetAttribute/sync-memops/pool", pooled);
        set_attr("cuPointerSetAttribute/sync-memops/pool/0", MC_POINTER_ATTR_SYNC_MEMOPS, 0,
                 pooled);
        sync_memops("cuPointerGetAttribute/sync-memops/pool/after-0", pooled);
        pool_attrs("default", pooled);
        PARITY_CHECK(mc_free_async(ctx, pooled, nullptr) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
    }

    {
        mc_mem_pool_props_t pp = {.handle_types = MC_MEM_HANDLE_POSIX_FD};
        mc_mem_pool_t *shared = nullptr;
        void *pooled;

        PARITY_CHECK(mc_mem_pool_create(ctx, &pp, &shared) == MC_OK);
        PARITY_CHECK(mc_malloc_from_pool_async(shared, KIB(4), nullptr, &pooled) == MC_OK);
        pool_attrs("shareable", pooled);
        PARITY_CHECK(mc_free_async(ctx, pooled, nullptr) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
        PARITY_CHECK(mc_mem_pool_destroy(shared) == MC_OK);
    }

    set_attr("cuPointerSetAttribute/sync-memops/unknown", MC_POINTER_ATTR_SYNC_MEMOPS, 1, label);
    set_attr("cuPointerSetAttribute/memory-type", MC_POINTER_ATTR_MEMORY_TYPE, 1, dev_ptr);
    set_attr("cuPointerSetAttribute/access-flags", MC_POINTER_ATTR_ACCESS_FLAGS, 1, dev_ptr);
    free_edges(host, label);

    PARITY_CHECK(mc_host_unregister(ctx, reg_dm) == MC_OK);
    PARITY_CHECK(mc_host_unregister(ctx, reg_portable) == MC_OK);
    free(reg_dm);
    free(reg_portable);
    PARITY_CHECK(mc_free(ctx, host) == MC_EINVAL); /* free_edges freed it */
    PARITY_CHECK(mc_free(ctx, managed) == MC_OK);
    PARITY_CHECK(mc_free(ctx, dev_ptr) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
