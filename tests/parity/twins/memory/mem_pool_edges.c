/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pool_edges.mc.c — mem_pool_edges.c against libmc.
 *
 *   cuMemPoolCreate / Destroy           ->  mc_mem_pool_create / destroy
 *   cuMemAllocAsync, cuMemAllocFromPoolAsync, cuMemFreeAsync
 *                                       ->  mc_malloc_async, mc_malloc_from_pool_async,
 *                                           mc_free_async
 *   cuMemPoolExportToShareableHandle    ->  mc_mem_pool_export
 *   cuMemPoolImportFromShareableHandle  ->  mc_mem_pool_import
 *   cuMemPoolExportPointer / ImportPointer
 *                                       ->  mc_mem_pool_export_pointer / import_pointer
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>

#define MIB(n) ((size_t)(n) << 20)

static mc_ctx_t *ctx;
static mc_stream_t *s;

static mc_mem_pool_t *place(const char *label, size_t max) {
    mc_status_t rc;
    mc_mem_pool_props_t pp = {.handle_types = MC_MEM_HANDLE_NONE, .max_size = max};
    mc_mem_pool_t *pool;
    void *p;

    PARITY_SECTION(label) {
        PARITY_CHECK(mc_mem_pool_create(ctx, &pp, &pool) == MC_OK);
    }

    PARITY_CHECK(pool != nullptr);
    rc = mc_malloc_from_pool_async(pool, 1, s, &p);
    PARITY_CHECK(rc == MC_OK && p != nullptr);
    PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    printf("%s -> %p\n", label, p);
    return pool;
}

static void *alloc(mc_mem_pool_t *pool, size_t n) {
    mc_status_t rc;
    void *p = nullptr;
    rc = mc_malloc_from_pool_async(pool, n, s, &p);

    PARITY_CHECK(rc == MC_OK && p != nullptr);
    return p;
}

static void import(const char *label, mc_mem_pool_t *imported, void *p) {
    mc_status_t rc;
    mc_mem_pool_ptr_export_t d;
    void *q;

    PARITY_CHECK(mc_mem_pool_export_pointer(ctx, p, &d) == MC_OK);
    PARITY_SECTION(label) {
        rc = mc_mem_pool_import_pointer(imported, &d, &q);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    printf("%s -> %p\n", label, q);
}

static void import_sized(const char *label, mc_mem_pool_t *imported, void *p, uint64_t size) {
    mc_status_t rc;
    mc_mem_pool_ptr_export_t d;
    void *q;

    PARITY_CHECK(mc_mem_pool_export_pointer(ctx, p, &d) == MC_OK);
    ((uint64_t *)d.reserved)[4] = size;
    PARITY_SECTION(label) {
        rc = mc_mem_pool_import_pointer(imported, &d, &q);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    if (q != nullptr) {
        mc_status_t freed = mc_free_async(ctx, q, s);
        char free_label[128];

        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
        snprintf(free_label, sizeof(free_label), "cuMemFreeAsync/imported/size/%llu",
                 (unsigned long long)size);
        PARITY_RESULT(free_label, "%s", parity_mc_status(freed));
        printf("%s -> %p\n", label, q);
    }
}

int main(void) {
    mc_status_t rc;
    mc_mem_pool_t *exact;
    mc_mem_pool_t *a;
    mc_mem_pool_t *b;
    mc_mem_pool_t *c;
    mc_mem_pool_t *d;
    mc_mem_pool_t *e;
    mc_mem_pool_t *pool;
    mc_mem_pool_t *imported;
    mc_mem_pool_props_t pp = {.handle_types = MC_MEM_HANDLE_POSIX_FD};
    void *p;
    void *q;
    void *r;
    void *v;
    void *w;
    void *x;
    int fd = -1;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);

    rc = mc_malloc_async(ctx, 1, s, &p);
    PARITY_CHECK(rc == MC_OK && p != nullptr);
    PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    printf("default pool -> %p\n", p);

    exact = place("cuMemPoolCreate/place/80MiB", MIB(80));
    a = place("cuMemPoolCreate/place/a", MIB(64));
    b = place("cuMemPoolCreate/place/b", MIB(64));
    c = place("cuMemPoolCreate/place/c", MIB(64));
    PARITY_SECTION("cuMemPoolDestroy/place/b") {
        PARITY_CHECK(mc_mem_pool_destroy(b) == MC_OK);
    }

    d = place("cuMemPoolCreate/place/d-32MiB", MIB(32));
    e = place("cuMemPoolCreate/place/e-32MiB", MIB(32));

    rc = mc_mem_pool_create(ctx, &pp, &pool);
    PARITY_CHECK(rc == MC_OK && pool != nullptr);
    p = alloc(pool, MIB(8));
    q = alloc(pool, MIB(32));
    x = alloc(pool, MIB(8));
    r = alloc(pool, MIB(40));
    w = alloc(pool, MIB(1));
    v = alloc(pool, 1000);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    printf("pointers -> p %p q %p x %p r %p w %p v %p\n", p, q, x, r, w, v);

    PARITY_CHECK(mc_mem_pool_export(pool, 0, &fd) == MC_OK);
    rc = mc_mem_pool_import(ctx, fd, 0, &imported);
    PARITY_CHECK(rc == MC_OK && imported != nullptr);
    import("cuMemPoolImportPointer/partial/chunk2", imported, w);
    import("cuMemPoolImportPointer/partial/chunk0", imported, p);
    import("cuMemPoolImportPointer/partial/chunks1-2", imported, r);
    import("cuMemPoolImportPointer/partial/chunk1-of-span", imported, x);
    import("cuMemPoolImportPointer/partial/chunks0-1", imported, q);
    import("cuMemPoolImportPointer/partial/chunks0-1/again", imported, q);
    import("cuMemPoolImportPointer/partial/chunks1-2/again", imported, r);

    import_sized("cuMemPoolImportPointer/size/1000", imported, v, 1000);
    import_sized("cuMemPoolImportPointer/size/999", imported, v, 999);
    import_sized("cuMemPoolImportPointer/size/1", imported, v, 1);
    import_sized("cuMemPoolImportPointer/size/0", imported, v, 0);
    import_sized("cuMemPoolImportPointer/size/1001", imported, v, 1001);
    import_sized("cuMemPoolImportPointer/size/1024", imported, v, 1024);
    import_sized("cuMemPoolImportPointer/size/1025", imported, v, 1025);
    import_sized("cuMemPoolImportPointer/size/16MiB", imported, v, MIB(16));

    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_CHECK(mc_mem_pool_destroy(exact) == MC_OK);
    PARITY_CHECK(mc_mem_pool_destroy(a) == MC_OK);
    PARITY_CHECK(mc_mem_pool_destroy(c) == MC_OK);
    PARITY_CHECK(mc_mem_pool_destroy(d) == MC_OK);
    PARITY_CHECK(mc_mem_pool_destroy(e) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
