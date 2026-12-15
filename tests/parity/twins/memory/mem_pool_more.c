/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pool_more.mc.c — mem_pool_more.c against libmc.  A libmc context has one
 * device, so the second device's pool is not made.
 *
 *   cuMemPoolExportToShareableHandle    ->  mc_mem_pool_export
 *   cuMemPoolImportFromShareableHandle  ->  mc_mem_pool_import
 *   cuMemPoolExportPointer              ->  mc_mem_pool_export_pointer
 *   cuMemPoolImportPointer              ->  mc_mem_pool_import_pointer
 *   cuDeviceSetMemPool                  ->  mc_mem_pool_set_current
 *   cuDeviceGetMemPool                  ->  mc_mem_pool_current
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>

#define MIB(n) ((size_t)(n) << 20)
#define BUSY MIB(512)

static mc_ctx_t *ctx;

/* `ptr` and `size` are the exported allocation's, in context `on`. */
static void show_export(mc_ctx_t *on, const char *label, const mc_mem_pool_ptr_export_t *d,
                        const char *ptr, size_t size) {
    const uint64_t *w = (const uint64_t *)d->reserved;
    unsigned long long blk = 0, base_blk = 0;
    char block[128];

    /* Words 0 and 2 differ by nature (the process and a stamp).  Word 5 is the
     * memory block id of the pointer's last chunk plus one; the ids themselves
     * are each library's own numbering, so only that relation is compared. */
    PARITY_CHECK(mc_pointer_get_attribute(on, ptr, MC_POINTER_ATTR_MEMORY_BLOCK_ID, &base_blk) ==
                 MC_OK);
    PARITY_CHECK(mc_pointer_get_attribute(on, ptr + size - 1, MC_POINTER_ATTR_MEMORY_BLOCK_ID,
                                          &blk) == MC_OK);
    printf("%s -> words 0 and 2 %llx %llx\n", label, (unsigned long long)w[0],
           (unsigned long long)w[2]);
    PARITY_RESULT(label, "%llx %llx %llx %llx %llx", (unsigned long long)w[1],
                  (unsigned long long)w[3], (unsigned long long)w[4], (unsigned long long)w[6],
                  (unsigned long long)w[7]);
    snprintf(block, sizeof(block), "%s/block", label);
    PARITY_RESULT(block, "%s", w[5] == blk + 1 ? "last chunk's block id + 1" : "other");
    printf("%s -> 0x%llx, block id 0x%llx first byte, 0x%llx last\n", block,
           (unsigned long long)w[5], base_blk, blk);
}

static void *first_ptr(mc_mem_pool_t *pool, mc_stream_t *s) {
    void *p = nullptr;

    PARITY_CHECK(mc_malloc_from_pool_async(pool, 1, s, &p) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    return p;
}

int main(void) {
    mc_stream_t *s;
    mc_mem_pool_t *pool;
    mc_mem_pool_t *imported;
    mc_mem_pool_t *a;
    mc_mem_pool_t *b;
    mc_mem_pool_t *c;
    mc_mem_pool_props_t pp = {.handle_types = MC_MEM_HANDLE_POSIX_FD};
    mc_mem_pool_ptr_export_t d = {};
    void *p;
    void *q;
    void *r = nullptr;
    void *big[2];
    int fd = -1;
    int n = 0;
    int fd2 = -1;
    mc_status_t rc;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    rc = mc_malloc_device(ctx, BUSY, &big[0]);
    PARITY_CHECK(rc == MC_OK && big[0] != nullptr);
    rc = mc_malloc_device(ctx, BUSY, &big[1]);
    PARITY_CHECK(rc == MC_OK && big[1] != nullptr);

    rc = mc_mem_pool_create(ctx, &pp, &pool);
    PARITY_CHECK(rc == MC_OK && pool != nullptr);
    PARITY_CHECK(mc_mem_pool_export(pool, 0, &fd) == MC_OK);
    PARITY_SECTION("cuMemPoolImportFromShareableHandle/own-fd/before-pointer") {
        rc = mc_mem_pool_import(ctx, fd, 0, &imported);
    }

    PARITY_RESULT("cuMemPoolImportFromShareableHandle/own-fd/before-pointer", "%s",
                  parity_mc_status(rc));

    rc = mc_malloc_from_pool_async(pool, MIB(16), s, &p);
    PARITY_CHECK(rc == MC_OK && p != nullptr);
    PARITY_SECTION("cuMemAllocFromPoolAsync/two-chunks") {
        PARITY_CHECK(mc_malloc_from_pool_async(pool, MIB(32), s, &q) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_SECTION("cuMemPoolExportPointer/two-chunks") {
        rc = mc_mem_pool_export_pointer(ctx, q, &d);
    }

    PARITY_RESULT("cuMemPoolExportPointer/two-chunks", "%s", parity_mc_status(rc));
    show_export(ctx, "cuMemPoolExportPointer/two-chunks", &d, q, MIB(32));
    PARITY_SECTION("cuMemPoolExportPointer/first-chunk") {
        PARITY_CHECK(mc_mem_pool_export_pointer(ctx, p, &d) == MC_OK);
    }

    show_export(ctx, "cuMemPoolExportPointer/first-chunk", &d, p, MIB(16));
    PARITY_CHECK(mc_mem_pool_export(pool, 0, &fd2) == MC_OK);
    PARITY_SECTION("cuMemPoolImportFromShareableHandle/own-fd/after-pointer") {
        rc = mc_mem_pool_import(ctx, fd2, 0, &imported);
    }

    PARITY_RESULT("cuMemPoolImportFromShareableHandle/own-fd/after-pointer", "%s",
                  parity_mc_status(rc));
    if (imported != nullptr) {
        PARITY_CHECK(mc_mem_pool_export_pointer(ctx, q, &d) == MC_OK);
        PARITY_SECTION("cuMemPoolImportPointer/two-chunks") {
            rc = mc_mem_pool_import_pointer(imported, &d, &r);
        }

        PARITY_RESULT("cuMemPoolImportPointer/two-chunks", "%s", parity_mc_status(rc));
        printf("cuMemPoolImportPointer/two-chunks -> %p\n", r);

        PARITY_SECTION("cuMemSetMemPool/imported") {
            rc = mc_mem_pool_set_current(ctx, imported);
        }

        PARITY_RESULT("cuMemSetMemPool/imported", "%s", parity_mc_status(rc));
        mc_mem_pool_t *current = nullptr;
        rc = mc_mem_pool_current(ctx, &current);
        PARITY_RESULT("cuMemSetMemPool/imported/current", "%s",
                      rc == MC_OK && current == imported ? "imported" : "other");
        mc_mem_pool_t *def = nullptr;
        PARITY_CHECK(mc_device_mem_pool(ctx, &def) == MC_OK);
        PARITY_CHECK(mc_mem_pool_set_current(ctx, def) == MC_OK);
    }

    rc = mc_malloc_from_pool_async(pool, MIB(1), s, &r);
    PARITY_CHECK(rc == MC_OK && r != nullptr);
    PARITY_CHECK(mc_memcpy_async(ctx, big[1], big[0], BUSY, s) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, r, big[0], MIB(1), s) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, r, s) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, q, s) == MC_OK);
    PARITY_SECTION("cuMemPoolDestroy/copy-running") {
        PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/after-destroy-copy-running") {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }

    pp.max_size = MIB(64);
    rc = mc_mem_pool_create(ctx, &pp, &a);
    PARITY_CHECK(rc == MC_OK && a != nullptr);
    rc = mc_mem_pool_create(ctx, &pp, &b);
    PARITY_CHECK(rc == MC_OK && b != nullptr);
    printf("reservation a %p b %p\n", first_ptr(a, s), first_ptr(b, s));
    PARITY_SECTION("cuMemPoolDestroy/room-a") {
        PARITY_CHECK(mc_mem_pool_destroy(a) == MC_OK);
    }

    PARITY_SECTION("cuMemPoolCreate/after-room") {
        PARITY_CHECK(mc_mem_pool_create(ctx, &pp, &c) == MC_OK);
    }

    PARITY_CHECK(c != nullptr);
    printf("reservation c %p\n", first_ptr(c, s));

    PARITY_SECTION("cuMemPoolExportToShareableHandle/max-64MiB") {
        PARITY_CHECK(mc_mem_pool_export(c, 0, &fd) == MC_OK);
    }

    rc = mc_malloc_from_pool_async(c, MIB(3), s, &r);
    PARITY_CHECK(rc == MC_OK && r != nullptr);
    PARITY_CHECK(mc_mem_pool_export_pointer(ctx, r, &d) == MC_OK);
    show_export(ctx, "cuMemPoolExportPointer/max-64MiB/3MiB", &d, r, MIB(3));

    PARITY_CHECK(mc_device_get_count(&n) == MC_OK);
    if (n >= 2) {
        mc_init_params_t on1 = {
            .size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES, .device = 1};
        mc_ctx_t *ctx1;
        mc_stream_t *s1;
        mc_mem_pool_t *other;

        PARITY_CHECK(mc_init_ex(&ctx1, &on1) == MC_OK);
        PARITY_CHECK(mc_stream_create(ctx1, &s1) == MC_OK);
        pp.max_size = 0;
        PARITY_CHECK(mc_mem_pool_create(ctx1, &pp, &other) == MC_OK);
        PARITY_SECTION("cuMemPoolExportToShareableHandle/device-1") {
            PARITY_CHECK(mc_mem_pool_export(other, 0, &fd) == MC_OK);
        }

        PARITY_CHECK(mc_malloc_from_pool_async(other, MIB(1), s1, &r) == MC_OK);
        PARITY_CHECK(mc_mem_pool_export_pointer(ctx1, r, &d) == MC_OK);
        show_export(ctx1, "cuMemPoolExportPointer/device-1", &d, r, MIB(1));
        PARITY_CHECK(mc_fini(ctx1) == MC_OK);
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
