/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_claims_pool.c — libmc's twin of libcuda-research's mem_claims_pool probe:
 * the same sections in the same order, with libmc's nearest calls.
 *
 *   cuMemGetDefaultMemPool, cuMemGetMemPool, cuDeviceGetMemPool
 *                                         ->  mc_device_mem_pool, mc_mem_pool_current
 *   cuMemSetMemPool, cuDeviceSetMemPool   ->  mc_mem_pool_set_current
 *   cuMemPoolCreate / cuMemPoolDestroy    ->  mc_mem_pool_create / _destroy
 *   cuMemPoolGetAttribute / SetAttribute  ->  mc_mem_pool_get_attribute / _set_attribute
 *   cuMemPoolTrimTo                       ->  mc_mem_pool_trim_to
 *   cuMemPoolGetAccess / SetAccess        ->  mc_mem_pool_get_access / _set_access
 *   cuMemPoolExportToShareableHandle      ->  mc_mem_pool_export
 *   cuMemPoolImportFromShareableHandle    ->  mc_mem_pool_import
 *   cuMemPoolExportPointer / ImportPointer ->  mc_mem_pool_export_pointer / _import_pointer
 *   cuMemAllocAsync / cuMemAllocFromPoolAsync ->  mc_malloc_async / mc_malloc_from_pool_async
 *   cuMemFreeAsync / cuMemFree            ->  mc_free_async / mc_free
 *   cuStreamQuery                         ->  mc_stream_query
 *   cuMemcpyDtoDAsync, cuMemcpyDtoH       ->  mc_memcpy_async, mc_memcpy
 *
 * Where libmc has no such call, its section still runs, empty, and prints
 * nothing; cuMemPoolCreate/props/device-attrs/fields and the other results
 * that read an attribute libmc does not have are not printed either:
 *   - managed pools, and the HOST, HOST_NUMA, NONE and NUMA-CURRENT locations:
 *     mc_mem_pool_props_t has no allocation type or location (a pool is a
 *     pinned pool of the context's device), and mc_device_mem_pool and
 *     mc_mem_pool_current take no location.  Likewise no managed pool exists to
 *     pass to the managed-location sections.
 *   - a second device's pool and current pool: a libmc context has one device.
 *   - a host pool as cuMemSetMemPool's mismatch argument: no host pool exists.
 *   - the FABRIC handle type: mc_mem_handle_type_t has NONE and POSIX_FD only.
 *   - the flags of cuMemPoolExportToShareableHandle and of
 *     cuMemPoolImportFromShareableHandle: those calls take no flags.
 *   - the attributes ALLOCATION_TYPE, EXPORT_HANDLE_TYPES, LOCATION_ID,
 *     LOCATION_TYPE, MAX_POOL_SIZE and HW_DECOMPRESS_ENABLED: mc_mem_pool_attr_t
 *     has the reuse, release threshold and watermark attributes only.
 *   - cuMemsetD32Async: libmc has no memset.  The probe's pattern is copied from
 *     pinned host memory with mc_memcpy_async instead (outside any section, so
 *     no compared call).
 *
 * A call that returns a pool or a pointer prints the name libmc's status maps
 * to, as parity_mc_status does.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MIB(n) ((size_t)(n) << 20)
#define PATTERN 0x5a17c0deU
#define COPY_BYTES (MIB(1024))

/* MAX_POOL_SIZE of `p`, as the probe's max-pool-size line prints it. */
static void max_pool_size(const char *label, mc_mem_pool_t *p) {
    uint64_t max = 0;

    PARITY_CHECK(mc_mem_pool_get_attribute(p, MC_MEM_POOL_ATTR_MAX_POOL_SIZE, &max) == MC_OK);
    PARITY_RESULT(label, "max-pool-size %llu", (unsigned long long)max);
}

/* The identity fields of a pool as its attributes read them: the probe's fields line. */
static void fields_result(const char *label, mc_mem_pool_t *p) {
    char buf[160];
    size_t n = sizeof(buf);

    static const struct {
        mc_mem_pool_attr_t attr;
        const char *name;
    } ints[] = {
        {MC_MEM_POOL_ATTR_ALLOCATION_TYPE, "alloc"},
        {MC_MEM_POOL_ATTR_EXPORT_HANDLE_TYPES, "export"},
        {MC_MEM_POOL_ATTR_LOCATION_ID, "loc-id"},
        {MC_MEM_POOL_ATTR_LOCATION_TYPE, "loc-type"},
    };

    size_t used = 0;
    uint64_t max = 0;

    buf[0] = '\0';
    for (size_t i = 0; i < sizeof(ints) / sizeof(ints[0]); i++) {
        int v = 0;
        PARITY_CHECK(mc_mem_pool_get_attribute(p, ints[i].attr, &v) == MC_OK);
        used += (size_t)snprintf(buf + used, n - used, "%s %d ", ints[i].name, v);
    }

    PARITY_CHECK(mc_mem_pool_get_attribute(p, MC_MEM_POOL_ATTR_MAX_POOL_SIZE, &max) == MC_OK);
    snprintf(buf + used, n - used, "max %llu ", (unsigned long long)max);
    PARITY_RESULT(label, "%s", buf);
}

static mc_ctx_t *ctx;
static mc_ctx_t *ctx1; /* device 1's primary context, when visible */

static mc_mem_pool_props_t props_of(mc_mem_handle_type_t h, size_t max) {
    mc_mem_pool_props_t p = {.handle_types = h, .max_size = max};

    return p;
}

static uint64_t get_u64(mc_mem_pool_t *pool, mc_mem_pool_attr_t a) {
    uint64_t v = 0;

    PARITY_CHECK(mc_mem_pool_get_attribute(pool, a, &v) == MC_OK);
    return v;
}

/* The probe's mem_line: the reserved and used watermarks and counters. */
static void mem_line(mc_mem_pool_t *pool, char *buf, size_t n) {
    unsigned long long rc_cur = get_u64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT);
    unsigned long long rc_high = get_u64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_HIGH);
    unsigned long long used_cur = get_u64(pool, MC_MEM_POOL_ATTR_USED_MEM_CURRENT);
    unsigned long long used_high = get_u64(pool, MC_MEM_POOL_ATTR_USED_MEM_HIGH);

    snprintf(buf, n, "reserved %llu reserved-high %llu used %llu used-high %llu", rc_cur, rc_high,
             used_cur, used_high);
}

static mc_status_t set_u64(mc_mem_pool_t *pool, mc_mem_pool_attr_t a, uint64_t v) {
    return mc_mem_pool_set_attribute(pool, a, &v);
}

static mc_status_t set_int(mc_mem_pool_t *pool, mc_mem_pool_attr_t a, int v) {
    return mc_mem_pool_set_attribute(pool, a, &v);
}

/* A pool that keeps its free memory: the release threshold is raised so a
 * synchronize does not give the chunks back. */
static mc_mem_pool_t *keep_pool(mc_mem_handle_type_t h) {
    mc_mem_pool_t *pool = nullptr;
    mc_mem_pool_props_t props = props_of(h, 0);

    PARITY_CHECK(mc_mem_pool_create(ctx, &props, &pool) == MC_OK);
    PARITY_CHECK(set_u64(pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD, ~(uint64_t)0) == MC_OK);
    return pool;
}

/* A stream-ordered free on `s1` that is pending behind a 1 GiB device copy
 * (`pending`), or completed by a synchronize.  Then an allocation on `s2`
 * from the same pool: did it get the freed address? */
static const char *reuse_after_free(mc_stream_t *s1, mc_stream_t *s2, mc_mem_pool_t *pool,
                                    int pending, void *src, void *dst) {
    mc_mem_pool_t *def = nullptr;
    void *a = nullptr;
    void *b = nullptr;
    int busy;
    const char *out;

    /* mc_malloc_async takes the device's current pool. */
    PARITY_CHECK(mc_device_mem_pool(ctx, &def) == MC_OK);
    PARITY_CHECK(mc_mem_pool_set_current(ctx, pool) == MC_OK);
    PARITY_CHECK(mc_malloc_async(ctx, MIB(1), s1, &a) == MC_OK);
    if (pending) {
        PARITY_CHECK(mc_memcpy_async(ctx, dst, src, COPY_BYTES, s1) == MC_OK);
    }

    PARITY_CHECK(mc_free_async(ctx, a, s1) == MC_OK);
    if (!pending) {
        PARITY_CHECK(mc_stream_synchronize(ctx, s1) == MC_OK);
    }

    busy = mc_stream_query(ctx, s1) == MC_ENOTREADY;
    PARITY_CHECK(mc_malloc_async(ctx, MIB(1), s2, &b) == MC_OK);
    out = b == a ? (busy ? "reused-while-pending" : "reused-completed")
                 : (busy ? "distinct-while-pending" : "distinct-completed");
    PARITY_CHECK(mc_free_async(ctx, b, s2) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s1) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s2) == MC_OK);
    PARITY_CHECK(mc_mem_pool_set_current(ctx, def) == MC_OK);
    return out;
}

static void parse_share(mc_mem_pool_ptr_export_t *share, const char *hex) {
    for (size_t i = 0; i < sizeof(share->reserved); i++) {
        unsigned int byte;

        PARITY_CHECK(sscanf(hex + 2 * i, "%2x", &byte) == 1);
        share->reserved[i] = (uint8_t)byte;
    }
}

static void format_share(char *hex, const mc_mem_pool_ptr_export_t *share) {
    for (size_t i = 0; i < sizeof(share->reserved); i++) {
        snprintf(hex + 2 * i, 3, "%02x", share->reserved[i]);
    }
}

static void send_byte(int fd, char c) {
    PARITY_CHECK(write(fd, &c, 1) == 1);
}

static void wait_byte(int fd, char want) {
    char c = 0;

    PARITY_CHECK(read(fd, &c, 1) == 1);
    PARITY_CHECK(c == want);
}

/* A device word, read through pinned host memory. */
static uint32_t read_word(void *p) {
    void *host = nullptr;
    uint32_t value;

    PARITY_CHECK(mc_malloc_host(ctx, sizeof(uint32_t), &host) == MC_OK && host != nullptr);
    PARITY_CHECK(mc_memcpy(ctx, host, p, sizeof(uint32_t)) == MC_OK);
    value = *(uint32_t *)host;
    PARITY_CHECK(mc_free(ctx, host) == MC_OK);
    return value;
}

/* The importer: imports the pool and three pointers, frees them in three ways
 * on the exporter's signal, and exits.  argv: child fd share1 share2 share3
 * go_fd ready_fd. */
static int child(int argc, char **argv) {
    mc_stream_t *stream;
    mc_mem_pool_t *imp = nullptr;
    mc_mem_pool_ptr_export_t s1;
    mc_mem_pool_ptr_export_t s2;
    mc_mem_pool_ptr_export_t s3;
    void *p1 = nullptr;
    void *p2 = nullptr;
    void *p3 = nullptr;
    int fd;
    int go_fd;
    int ready_fd;
    mc_status_t rc;

    PARITY_CHECK(argc == 8);
    fd = atoi(argv[2]);
    parse_share(&s1, argv[3]);
    parse_share(&s2, argv[4]);
    parse_share(&s3, argv[5]);
    go_fd = atoi(argv[6]);
    ready_fd = atoi(argv[7]);

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &stream) == MC_OK);

    PARITY_SECTION("cuMemPoolImportFromShareableHandle/child") {
        rc = mc_mem_pool_import(ctx, fd, 0, &imp);
    }

    PARITY_RESULT("cuMemPoolImportFromShareableHandle/child", "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
    close(fd);

    PARITY_SECTION("cuMemPoolImportPointer/held/child") {
        rc = mc_mem_pool_import_pointer(imp, &s1, &p1);
    }

    PARITY_RESULT("cuMemPoolImportPointer/held/child", "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
    PARITY_RESULT("cuMemPoolImportPointer/held/child/read", "0x%x", read_word(p1));
    send_byte(ready_fd, 'R');
    wait_byte(go_fd, 'G');

    /* The exporter has freed its own pointer while this one is still held. */
    PARITY_SECTION("cuMemPoolImportPointer/second/child") {
        rc = mc_mem_pool_import_pointer(imp, &s2, &p2);
    }

    PARITY_RESULT("cuMemPoolImportPointer/second/child", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemFree/imported/child") {
        rc = mc_free(ctx, p2);
    }

    PARITY_RESULT("cuMemFree/imported/child", "%s", parity_mc_status(rc));
    send_byte(ready_fd, 'R');

    PARITY_SECTION("cuMemPoolImportPointer/third/child") {
        rc = mc_mem_pool_import_pointer(imp, &s3, &p3);
    }

    PARITY_RESULT("cuMemPoolImportPointer/third/child", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemFreeAsync/imported/child") {
        rc = mc_free_async(ctx, p3, stream);
    }

    PARITY_RESULT("cuMemFreeAsync/imported/child", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamSynchronize/imported-free/child") {
        rc = mc_stream_synchronize(ctx, stream);
    }

    PARITY_RESULT("cuStreamSynchronize/imported-free/child", "%s", parity_mc_status(rc));
    send_byte(ready_fd, 'R');
    wait_byte(go_fd, 'X');

    PARITY_SECTION("cuMemPoolDestroy/imported/child") {
        rc = mc_mem_pool_destroy(imp);
    }

    PARITY_RESULT("cuMemPoolDestroy/imported/child", "%s", parity_mc_status(rc));

    PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}

int main(int argc, char **argv) {
    mc_stream_t *stream;
    mc_stream_t *s1;
    mc_stream_t *s2;
    mc_mem_pool_t *def = nullptr;
    mc_mem_pool_t *cur = nullptr;
    mc_mem_pool_t *pool = nullptr;
    mc_mem_pool_t *pool1 = nullptr;
    char line[256];
    mc_mem_pool_t *imported = nullptr;
    mc_mem_pool_t *exp_pool = nullptr;
    mc_mem_location_t dloc = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};
    mc_mem_location_t dloc1 = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 1};
    mc_mem_access_desc_t acc;
    mc_mem_pool_ptr_export_t share1;
    mc_mem_pool_ptr_export_t share2;
    mc_mem_pool_ptr_export_t share3;
    mc_mem_pool_ptr_export_t unshared;
    mc_mem_pool_props_t props;
    void *a = nullptr;
    void *b = nullptr;
    void *x = nullptr;
    void *y = nullptr;
    void *q1 = nullptr;
    void *q2 = nullptr;
    void *q3 = nullptr;
    void *q4 = nullptr;
    void *pat[3] = {nullptr, nullptr, nullptr};
    int ndev = 0;
    int fd = -1;
    int none_fd = -1;
    int flag = 0;
    int to_child[2];
    int from_child[2];
    int inherited_fd;
    int inherited_go;
    int inherited_ready;
    int status = 0;
    pid_t pid;
    mc_status_t rc = MC_OK;
    const char *obs = "";
    uint32_t flags = 0;
    char share_arg[2 * sizeof(share1.reserved) + 1];
    char share2_arg[sizeof(share_arg)];
    char share3_arg[sizeof(share_arg)];
    char fd_arg[16];
    char go_arg[16];
    char ready_arg[16];
    struct stat st;

    if (argc >= 2 && strcmp(argv[1], "child") == 0) {
        return child(argc, argv);
    }

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&ndev) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &stream) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s1) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s2) == MC_OK);
    PARITY_RESULT("cuDeviceGetCount/visible", "%d", ndev);
    /* As the probe retains device 1's primary context, which holds its UVM registration. */
    if (ndev >= 2) {
        PARITY_CHECK(mc_device_primary_ctx_retain(&ctx1, 1) == MC_OK);
    }

    PARITY_CHECK(mc_malloc_device(ctx, COPY_BYTES, &x) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, COPY_BYTES, &y) == MC_OK);

    /* cuMemGetDefaultMemPool: the claims on location and allocation type.  libmc's
     * default pool is the device's pinned pool only: the other locations and the
     * managed type have no section result. */
    PARITY_CHECK(mc_device_mem_pool(ctx, &def) == MC_OK);
    PARITY_SECTION("cuMemGetDefaultMemPool/first") {
        rc = mc_device_mem_pool(ctx, &pool);
    }

    PARITY_RESULT("cuMemGetDefaultMemPool/first", "%s non-null %d", parity_mc_status(rc),
                  pool != nullptr);
    PARITY_SECTION("cuMemGetDefaultMemPool/second") {
        rc = mc_device_mem_pool(ctx, &pool1);
    }

    PARITY_RESULT("cuMemGetDefaultMemPool/second", "%s same-as-first %d", parity_mc_status(rc),
                  pool1 == pool);
    PARITY_SECTION("cuMemGetDefaultMemPool/loc/host") {}
    PARITY_SECTION("cuMemGetDefaultMemPool/loc/host-numa") {}
    PARITY_SECTION("cuMemGetDefaultMemPool/managed/device") {}
    PARITY_SECTION("cuMemGetDefaultMemPool/managed/none-loc") {}
    PARITY_SECTION("cuMemGetDefaultMemPool/other/none-pinned") {}
    PARITY_SECTION("cuMemGetDefaultMemPool/other/host-managed") {}
    PARITY_SECTION("cuMemGetDefaultMemPool/other/numa-current-pinned") {}
    PARITY_SECTION("cuMemGetDefaultMemPool/device-99") {}
    PARITY_SECTION("cuMemGetDefaultMemPool/host-numa-1") {}

    /* The default pool's own attributes. */
    fields_result("cuMemPoolGetAttribute/default/fields", def);

    /* cuMemGetMemPool: the device's pinned current pool, before anything is set. */
    PARITY_SECTION("cuMemGetMemPool/initial") {
        rc = mc_mem_pool_current(ctx, &cur);
    }

    PARITY_RESULT("cuMemGetMemPool/initial", "%s is-default %d", parity_mc_status(rc), cur == def);
    PARITY_SECTION("cuMemGetMemPool/host/pinned") {}
    PARITY_SECTION("cuMemGetMemPool/other/none-pinned") {}
    PARITY_SECTION("cuMemGetMemPool/other/host-managed") {}

    /* cuMemPoolCreate: handle, location, maxSize, usage and managed-pool claims.  The
     * device pool with handle NONE is the only one libmc makes; the others are not
     * representable (see the header comment). */
    props = props_of(MC_MEM_HANDLE_NONE, 0);
    PARITY_SECTION("cuMemPoolCreate/handle") {
        rc = mc_mem_pool_create(ctx, &props, &pool);
    }

    PARITY_RESULT("cuMemPoolCreate/handle", "%s non-null %d", parity_mc_status(rc),
                  pool != nullptr);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    props = props_of(MC_MEM_HANDLE_POSIX_FD, 0);
    PARITY_SECTION("cuMemPoolCreate/props/device-attrs") {
        rc = mc_mem_pool_create(ctx, &props, &pool);
    }

    PARITY_RESULT("cuMemPoolCreate/props/device-attrs", "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
    fields_result("cuMemPoolCreate/props/device-attrs/fields", pool);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    if (ndev >= 2) {
        /* A second device's pool: libmc's pools are their context's device's, so
         * it is made in device 1's context. */
        props = props_of(MC_MEM_HANDLE_NONE, 0);
        PARITY_SECTION("cuMemPoolCreate/props/device-1") {
            rc = mc_mem_pool_create(ctx1, &props, &pool1);
        }

        PARITY_RESULT("cuMemPoolCreate/props/device-1", "%s", parity_mc_status(rc));
        if (rc == MC_OK) {
            fields_result("cuMemPoolCreate/props/device-1/fields", pool1);
        }

        PARITY_CHECK(rc == MC_OK && mc_mem_pool_destroy(pool1) == MC_OK);
        pool1 = nullptr;
    }

    PARITY_SECTION("cuMemPoolCreate/host/none") {}
    PARITY_SECTION("cuMemPoolCreate/host/posix-fd") {}
    PARITY_SECTION("cuMemPoolCreate/host-numa/node0") {}
    PARITY_SECTION("cuMemPoolCreate/host-numa/node1") {}
    PARITY_SECTION("cuMemPoolCreate/host-numa/posix-fd") {}
    PARITY_SECTION("cuMemPoolCreate/host-numa-current") {}

    /* Default access: the device pool from its device.  The host and NUMA pools
     * have no libmc form, so their sections are empty. */
    PARITY_SECTION("cuMemPoolCreate/access/device") {
        rc = mc_mem_pool_get_access(def, &dloc, &flags);
    }

    PARITY_RESULT("cuMemPoolCreate/access/device", "%s flags 0x%x", parity_mc_status(rc),
                  (unsigned int)flags);
    PARITY_SECTION("cuMemPoolCreate/access/host") {}
    PARITY_SECTION("cuMemPoolCreate/access/host-numa") {}
    if (ndev >= 2) {
        PARITY_SECTION("cuMemPoolCreate/access/device-other") {
            rc = mc_mem_pool_get_access(def, &dloc1, &flags);
        }

        PARITY_RESULT("cuMemPoolCreate/access/device-other", "%s flags 0x%x", parity_mc_status(rc),
                      (unsigned int)flags);
    }

    /* maxSize 0 and a size: MAX_POOL_SIZE as the pool reports it. */
    props = props_of(MC_MEM_HANDLE_NONE, 0);
    PARITY_CHECK(mc_mem_pool_create(ctx, &props, &pool) == MC_OK);
    max_pool_size("cuMemPoolCreate/max-size-zero", pool);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
    props = props_of(MC_MEM_HANDLE_NONE, MIB(64));
    PARITY_CHECK(mc_mem_pool_create(ctx, &props, &pool) == MC_OK);
    max_pool_size("cuMemPoolCreate/max-size-64MiB", pool);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
    props = props_of(MC_MEM_HANDLE_NONE, (size_t)1 << 50);
    PARITY_SECTION("cuMemPoolCreate/huge-max") {
        rc = mc_mem_pool_create(ctx, &props, &pool);
    }

    PARITY_RESULT("cuMemPoolCreate/huge-max", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
    }

    /* FABRIC handles: mc_mem_handle_type_t has no such value. */
    PARITY_SECTION("cuMemPoolCreate/fabric") {}

    /* Managed pools: mc_mem_pool_props_t has no allocation type, so none is made. */
    PARITY_SECTION("cuMemPoolCreate/managed/valid") {}
    PARITY_SECTION("cuMemPoolCreate/managed/maxsize") {}
    PARITY_SECTION("cuMemPoolCreate/managed/posix-fd") {}
    PARITY_SECTION("cuMemPoolCreate/managed/usage") {}
    PARITY_SECTION("cuMemPoolCreate/managed/loc-device") {}

    /* cuMemPoolGetAttribute: the hardware-decompression attribute of a pool libmc made. */
    props = props_of(MC_MEM_HANDLE_NONE, 0);
    PARITY_CHECK(mc_mem_pool_create(ctx, &props, &pool) == MC_OK);
    {
        int hw = 0;

        PARITY_SECTION("cuMemPoolGetAttribute/hw-decompress") {
            rc = mc_mem_pool_get_attribute(pool, MC_MEM_POOL_ATTR_HW_DECOMPRESS_ENABLED, &hw);
        }

        PARITY_RESULT("cuMemPoolGetAttribute/hw-decompress", "%s value %d", parity_mc_status(rc),
                      hw);
    }

    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    /* Destroy: the current pool, the default pool, NULL. */
    props = props_of(MC_MEM_HANDLE_NONE, 0);
    PARITY_CHECK(mc_mem_pool_create(ctx, &props, &pool) == MC_OK);
    PARITY_CHECK(mc_mem_pool_set_current(ctx, pool) == MC_OK);
    PARITY_SECTION("cuMemPoolDestroy/current-pool/destroy") {
        rc = mc_mem_pool_destroy(pool);
    }

    PARITY_RESULT("cuMemPoolDestroy/current-pool/destroy", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemPoolDestroy/current-pool/current") {
        rc = mc_mem_pool_current(ctx, &cur);
    }

    PARITY_RESULT("cuMemPoolDestroy/current-pool/current", "%s is-default %d", parity_mc_status(rc),
                  cur == def);
    PARITY_SECTION("cuMemPoolDestroy/default") {
        rc = mc_mem_pool_destroy(def);
    }

    PARITY_RESULT("cuMemPoolDestroy/default", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemPoolDestroy/null") {
        rc = mc_mem_pool_destroy(nullptr);
    }

    PARITY_RESULT("cuMemPoolDestroy/null", "%s", parity_mc_status(rc));

    /* Attributes and watermarks of a keep pool: a 1 MiB allocation freed and synchronized. */
    pool = keep_pool(MC_MEM_HANDLE_NONE);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, MIB(1), stream, &a) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, a, stream) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolSetAttribute/watermarks/before", "%s", line);

    /* The reserved high watermark takes 0 only, and a reset clears it. */
    rc = set_u64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_HIGH, 1);
    PARITY_RESULT("cuMemPoolSetAttribute/reserved-high/nonzero", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_mem_pool_trim_to(pool, 0) == MC_OK);
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolTrimTo/keep/after-trim-zero", "%s", line);
    PARITY_SECTION("cuMemPoolSetAttribute/reserved-high/zero") {
        rc = set_u64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_HIGH, 0);
    }

    PARITY_RESULT("cuMemPoolSetAttribute/reserved-high/zero", "%s", parity_mc_status(rc));
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolSetAttribute/reserved-high/zero/after", "%s", line);
    PARITY_SECTION("cuMemPoolSetAttribute/used-high/zero") {
        rc = set_u64(pool, MC_MEM_POOL_ATTR_USED_MEM_HIGH, 0);
    }

    PARITY_RESULT("cuMemPoolSetAttribute/used-high/zero", "%s", parity_mc_status(rc));
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolSetAttribute/used-high/zero/after", "%s", line);
    PARITY_SECTION("cuMemPoolSetAttribute/read-only") {
        rc = set_u64(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT, 0);
    }

    PARITY_RESULT("cuMemPoolSetAttribute/read-only", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemPoolSetAttribute/unknown-attribute") {
        rc = set_int(pool, (mc_mem_pool_attr_t)0x7000, 0);
    }

    PARITY_RESULT("cuMemPoolSetAttribute/unknown-attribute", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    /* Reuse of a free across streams: opportunistic (completed) and internal (pending)
     * dependencies, each on and off. */
    pool = keep_pool(MC_MEM_HANDLE_NONE);
    PARITY_CHECK(mc_mem_pool_get_attribute(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC,
                                           &flag) == MC_OK);
    PARITY_RESULT("cuMemPoolSetAttribute/defaults/opportunistic", "%d", flag);
    PARITY_CHECK(mc_mem_pool_get_attribute(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES,
                                           &flag) == MC_OK);
    PARITY_RESULT("cuMemPoolSetAttribute/defaults/internal", "%d", flag);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    pool = keep_pool(MC_MEM_HANDLE_NONE);
    PARITY_SECTION("cuMemPoolSetAttribute/opportunistic/off") {
        rc = set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 0);
        obs = rc == MC_OK ? reuse_after_free(s1, s2, pool, 0, x, y) : "not-set";
    }

    PARITY_RESULT("cuMemPoolSetAttribute/opportunistic/off", "%s %s", parity_mc_status(rc), obs);
    PARITY_SECTION("cuMemPoolSetAttribute/opportunistic/on") {
        rc = set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 1);
        obs = rc == MC_OK ? reuse_after_free(s1, s2, pool, 0, x, y) : "not-set";
    }

    PARITY_RESULT("cuMemPoolSetAttribute/opportunistic/on", "%s %s", parity_mc_status(rc), obs);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    pool = keep_pool(MC_MEM_HANDLE_NONE);
    PARITY_SECTION("cuMemPoolSetAttribute/internal/off") {
        rc = set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES, 0);
        obs = rc == MC_OK ? reuse_after_free(s1, s2, pool, 1, x, y) : "not-set";
    }

    PARITY_RESULT("cuMemPoolSetAttribute/internal/off", "%s %s", parity_mc_status(rc), obs);
    PARITY_SECTION("cuMemPoolSetAttribute/internal/on") {
        rc = set_int(pool, MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES, 1);
        obs = rc == MC_OK ? reuse_after_free(s1, s2, pool, 1, x, y) : "not-set";
    }

    PARITY_RESULT("cuMemPoolSetAttribute/internal/on", "%s %s", parity_mc_status(rc), obs);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    /* cuMemPoolTrimTo: below the minimum, outstanding allocations, unobserved frees, NULL. */
    pool = keep_pool(MC_MEM_HANDLE_NONE);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, MIB(1), stream, &a) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, a, stream) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolTrimTo/below-min/before", "%s", line);
    PARITY_SECTION("cuMemPoolTrimTo/below-min/64MiB") {
        rc = mc_mem_pool_trim_to(pool, MIB(64));
    }

    PARITY_RESULT("cuMemPoolTrimTo/below-min/64MiB", "%s", parity_mc_status(rc));
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolTrimTo/below-min/64MiB/after", "%s", line);
    PARITY_SECTION("cuMemPoolTrimTo/zero") {
        rc = mc_mem_pool_trim_to(pool, 0);
    }

    PARITY_RESULT("cuMemPoolTrimTo/zero", "%s", parity_mc_status(rc));
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolTrimTo/zero/after", "%s", line);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    pool = keep_pool(MC_MEM_HANDLE_NONE);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, MIB(1), stream, &a) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, MIB(1), stream, &b) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, b, stream) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    PARITY_SECTION("cuMemPoolTrimTo/outstanding/live-allocation") {
        rc = mc_mem_pool_trim_to(pool, 0);
    }

    PARITY_RESULT("cuMemPoolTrimTo/outstanding/live-allocation", "%s", parity_mc_status(rc));
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolTrimTo/outstanding/live-allocation/after", "%s", line);
    PARITY_CHECK(mc_free_async(ctx, a, stream) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    pool = keep_pool(MC_MEM_HANDLE_NONE);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, MIB(1), s1, &a) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, y, x, COPY_BYTES, s1) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, a, s1) == MC_OK);
    PARITY_SECTION("cuMemPoolTrimTo/unobserved-free/trim") {
        rc = mc_mem_pool_trim_to(pool, 0);
    }

    PARITY_RESULT("cuMemPoolTrimTo/unobserved-free/trim", "%s", parity_mc_status(rc));
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolTrimTo/unobserved-free/trim/after", "%s", line);
    PARITY_CHECK(mc_stream_synchronize(ctx, s1) == MC_OK);
    PARITY_CHECK(mc_mem_pool_trim_to(pool, 0) == MC_OK);
    mem_line(pool, line, sizeof(line));
    PARITY_RESULT("cuMemPoolTrimTo/unobserved-free/after-sync", "%s", line);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
    PARITY_SECTION("cuMemPoolTrimTo/null-pool") {
        rc = mc_mem_pool_trim_to(nullptr, 0);
    }

    PARITY_RESULT("cuMemPoolTrimTo/null-pool", "%s", parity_mc_status(rc));

    /* cuMemSetMemPool and cuMemGetMemPool: location and type, device equivalence, the
     * other device, the managed type.  Only the device's pinned pool is settable here. */
    pool = keep_pool(MC_MEM_HANDLE_NONE);
    PARITY_SECTION("cuMemSetMemPool/device/pinned") {
        rc = mc_mem_pool_set_current(ctx, pool);
    }

    PARITY_RESULT("cuMemSetMemPool/device/pinned", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuDeviceGetMemPool/after-cuMemSetMemPool") {
        rc = mc_mem_pool_current(ctx, &cur);
    }

    PARITY_RESULT("cuDeviceGetMemPool/after-cuMemSetMemPool", "%s is-own %d", parity_mc_status(rc),
                  cur == pool);
    PARITY_SECTION("cuMemGetMemPool/after-set") {
        rc = mc_mem_pool_current(ctx, &cur);
    }

    PARITY_RESULT("cuMemGetMemPool/after-set", "%s is-own %d", parity_mc_status(rc), cur == pool);
    PARITY_CHECK(mc_mem_pool_set_current(ctx, def) == MC_OK);
    PARITY_SECTION("cuMemSetMemPool/device/default") {
        rc = mc_mem_pool_set_current(ctx, def);
    }

    PARITY_RESULT("cuMemSetMemPool/device/default", "%s", parity_mc_status(rc));

    /* A host pool as the mismatched argument, a managed type, an invalid type and
     * a NONE location: libmc has no host pool, managed type or location argument. */
    PARITY_SECTION("cuMemSetMemPool/mismatch/location") {}
    PARITY_SECTION("cuMemSetMemPool/mismatch/type") {}
    PARITY_SECTION("cuMemSetMemPool/type/invalid") {}
    PARITY_SECTION("cuMemSetMemPool/none-loc/pinned") {}
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);

    PARITY_SECTION("cuMemSetMemPool/none-loc/managed") {}
    PARITY_SECTION("cuMemGetMemPool/managed-none") {}
    PARITY_SECTION("cuMemPoolDestroy/managed-none/destroy") {}

    if (ndev >= 2) {
        /* The other device's pool, made and made current in its context, and
         * allocated from on device 0's stream as the probe does.  libmc frees
         * such a piece on a stream of the pool's context. */
        props = props_of(MC_MEM_HANDLE_NONE, 0);
        PARITY_CHECK(mc_mem_pool_create(ctx1, &props, &pool1) == MC_OK);
        PARITY_SECTION("cuMemSetMemPool/other-device/set") {
            rc = mc_mem_pool_set_current(ctx1, pool1);
        }

        PARITY_RESULT("cuMemSetMemPool/other-device/set", "%s", parity_mc_status(rc));
        {
            void *q5 = nullptr;

            PARITY_SECTION("cuMemSetMemPool/other-device/alloc-from-pool") {
                rc = mc_malloc_from_pool_async(pool1, MIB(1), stream, &q5);
            }

            PARITY_RESULT("cuMemSetMemPool/other-device/alloc-from-pool", "%s",
                          parity_mc_status(rc));
            if (rc == MC_OK) {
                PARITY_CHECK(mc_free_async(ctx1, q5, nullptr) == MC_OK);
            }
        }

        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
        PARITY_CHECK(mc_device_mem_pool(ctx1, &cur) == MC_OK);
        PARITY_CHECK(mc_mem_pool_set_current(ctx1, cur) == MC_OK);
        PARITY_CHECK(mc_mem_pool_destroy(pool1) == MC_OK);
        pool1 = nullptr;

        /* SetAccess: a peer device's visibility of a device pool. */
        pool = keep_pool(MC_MEM_HANDLE_NONE);
        acc.location = dloc1;
        acc.flags = MC_POINTER_ACCESS_READWRITE;
        PARITY_SECTION("cuMemPoolSetAccess/device/peer-rw") {
            rc = mc_mem_pool_set_access(pool, &acc, 1);
        }

        PARITY_RESULT("cuMemPoolSetAccess/device/peer-rw", "%s", parity_mc_status(rc));
        PARITY_SECTION("cuMemPoolGetAccess/device/peer-after-rw") {
            rc = mc_mem_pool_get_access(pool, &dloc1, &flags);
        }

        PARITY_RESULT("cuMemPoolGetAccess/device/peer-after-rw", "%s flags 0x%x",
                      parity_mc_status(rc), (unsigned int)flags);
        acc.flags = MC_POINTER_ACCESS_NONE;
        PARITY_SECTION("cuMemPoolSetAccess/device/peer-none") {
            rc = mc_mem_pool_set_access(pool, &acc, 1);
        }

        PARITY_RESULT("cuMemPoolSetAccess/device/peer-none", "%s", parity_mc_status(rc));
        PARITY_SECTION("cuMemPoolGetAccess/device/peer-after-none") {
            rc = mc_mem_pool_get_access(pool, &dloc1, &flags);
        }

        PARITY_RESULT("cuMemPoolGetAccess/device/peer-after-none", "%s flags 0x%x",
                      parity_mc_status(rc), (unsigned int)flags);
        PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
    }

    /* Export: the pool's handle, the handle type's form, flags, the pointer's export, and the
     * unshared pool. */
    props = props_of(MC_MEM_HANDLE_POSIX_FD, 0);
    PARITY_CHECK(mc_mem_pool_create(ctx, &props, &exp_pool) == MC_OK);
    PARITY_SECTION("cuMemPoolExportToShareableHandle/posix-fd") {
        rc = mc_mem_pool_export(exp_pool, 0, &fd);
    }

    PARITY_RESULT("cuMemPoolExportToShareableHandle/posix-fd", "%s fd-valid %d",
                  parity_mc_status(rc), fd >= 0);
    PARITY_CHECK(rc == MC_OK);
    PARITY_RESULT("cuMemPoolExportToShareableHandle/posix-fd/kind", "%s",
                  fd < 0 || fstat(fd, &st) != 0 ? "unstatable"
                  : S_ISREG(st.st_mode)         ? "regular"
                  : S_ISCHR(st.st_mode)         ? "char"
                                                : "other");
    PARITY_SECTION("cuMemPoolExportToShareableHandle/flags-nonzero") {
        rc = mc_mem_pool_export(exp_pool, 1, &none_fd);
    }

    PARITY_RESULT("cuMemPoolExportToShareableHandle/flags-nonzero", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        close(none_fd);
    }

    PARITY_SECTION("cuMemPoolExportToShareableHandle/none") {
        rc = mc_mem_pool_export(def, 0, &none_fd);
    }

    PARITY_RESULT("cuMemPoolExportToShareableHandle/none", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        close(none_fd);
    }

    PARITY_CHECK(mc_malloc_from_pool_async(exp_pool, MIB(1), stream, &q1) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(exp_pool, MIB(1), stream, &q2) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(exp_pool, MIB(1), stream, &q3) == MC_OK);
    /* cuMemsetD32Async has no libmc form: each MiB is copied from a pinned pattern. */
    for (int i = 0; i < 3; i++) {
        uint32_t *words;
        void *dst = i == 0 ? q1 : i == 1 ? q2 : q3;

        PARITY_CHECK(mc_malloc_host(ctx, MIB(1), &pat[i]) == MC_OK);
        words = pat[i];
        for (size_t w = 0; w < MIB(1) / sizeof(uint32_t); w++) {
            words[w] = PATTERN + (uint32_t)i;
        }

        PARITY_CHECK(mc_memcpy_async(ctx, dst, pat[i], MIB(1), stream) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    PARITY_SECTION("cuMemPoolExportPointer/1MiB") {
        rc = mc_mem_pool_export_pointer(ctx, q1, &share1);
    }

    PARITY_RESULT("cuMemPoolExportPointer/1MiB", "%s", parity_mc_status(rc));
    PARITY_CHECK(rc == MC_OK);
    {
        int nonzero = 0;

        for (size_t i = 0; i < sizeof(share1.reserved); i++) {
            nonzero |= share1.reserved[i] != 0;
        }

        PARITY_RESULT("cuMemPoolExportPointer/1MiB/data-nonzero", "%d", nonzero);
    }

    PARITY_CHECK(mc_mem_pool_export_pointer(ctx, q2, &share2) == MC_OK);
    PARITY_CHECK(mc_mem_pool_export_pointer(ctx, q3, &share3) == MC_OK);

    /* A pointer from a pool that was never shared. */
    PARITY_SECTION("cuMemPoolExportPointer/unshared-pool") {
        void *u_ptr = nullptr;
        mc_mem_pool_t *plain = keep_pool(MC_MEM_HANDLE_NONE);

        PARITY_CHECK(mc_malloc_from_pool_async(plain, MIB(1), stream, &u_ptr) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
        rc = mc_mem_pool_export_pointer(ctx, u_ptr, &unshared);
        PARITY_CHECK(mc_free_async(ctx, u_ptr, stream) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
        PARITY_CHECK(mc_mem_pool_destroy(plain) == MC_OK);
    }

    PARITY_RESULT("cuMemPoolExportPointer/unshared-pool", "%s", parity_mc_status(rc));

    /* Import in this process: the handle's flags, its pool's fields, and its refusals to create or
     * become current. */
    PARITY_SECTION("cuMemPoolImportFromShareableHandle/flags-nonzero") {
        rc = mc_mem_pool_import(ctx, fd, 1, &imported);
    }

    PARITY_RESULT("cuMemPoolImportFromShareableHandle/flags-nonzero", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemPoolImportFromShareableHandle/own-process") {
        rc = mc_mem_pool_import(ctx, fd, 0, &imported);
    }

    PARITY_RESULT("cuMemPoolImportFromShareableHandle/own-process", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        fields_result("cuMemPoolGetAttribute/imported/fields", imported);
        PARITY_SECTION("cuMemAllocFromPoolAsync/imported/own-process") {
            rc = mc_malloc_from_pool_async(imported, MIB(1), stream, &q4);
        }

        PARITY_RESULT("cuMemAllocFromPoolAsync/imported/own-process", "%s", parity_mc_status(rc));
        if (rc == MC_OK) {
            PARITY_CHECK(mc_free_async(ctx, q4, stream) == MC_OK);
            PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
        }

        PARITY_SECTION("cuDeviceSetMemPool/imported/own-process") {
            rc = mc_mem_pool_set_current(ctx, imported);
        }

        PARITY_RESULT("cuDeviceSetMemPool/imported/own-process", "%s", parity_mc_status(rc));
        if (rc == MC_OK) {
            PARITY_CHECK(mc_mem_pool_set_current(ctx, def) == MC_OK);
        }
    }

    /* The second process imports the pool and three pointers; the exporter frees its first pointer
     * while the importer holds it, then the importer frees the second and third, and the exporter
     * frees the third last. */
    format_share(share_arg, &share1);
    format_share(share2_arg, &share2);
    format_share(share3_arg, &share3);
    PARITY_CHECK(pipe(to_child) == 0);
    PARITY_CHECK(pipe(from_child) == 0);
    inherited_fd = dup(fd);
    inherited_go = to_child[0];
    inherited_ready = from_child[1];
    PARITY_CHECK(inherited_fd >= 0);
    snprintf(fd_arg, sizeof(fd_arg), "%d", inherited_fd);
    snprintf(go_arg, sizeof(go_arg), "%d", inherited_go);
    snprintf(ready_arg, sizeof(ready_arg), "%d", inherited_ready);
    fflush(stdout);
    pid = fork();
    PARITY_CHECK(pid >= 0);
    if (pid == 0) {
        execl("/proc/self/exe", "mem_claims_pool", "child", fd_arg, share_arg, share2_arg,
              share3_arg, go_arg, ready_arg, (char *)nullptr);
        _exit(127);
    }

    close(inherited_fd);
    close(to_child[0]);
    close(from_child[1]);

    wait_byte(from_child[0], 'R');
    mem_line(exp_pool, line, sizeof(line));
    PARITY_RESULT("cuMemFreeAsync/exporter/while-held/before", "%s", line);
    PARITY_SECTION("cuMemFreeAsync/exporter/while-held") {
        rc = mc_free_async(ctx, q1, stream);
    }

    PARITY_RESULT("cuMemFreeAsync/exporter/while-held", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    mem_line(exp_pool, line, sizeof(line));
    PARITY_RESULT("cuMemFreeAsync/exporter/while-held/after", "%s", line);
    send_byte(to_child[1], 'G');
    wait_byte(from_child[0], 'R');
    wait_byte(from_child[0], 'R');

    PARITY_SECTION("cuMemFreeAsync/exporter-after-importer") {
        rc = mc_free_async(ctx, q3, stream);
    }

    PARITY_RESULT("cuMemFreeAsync/exporter-after-importer", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    mem_line(exp_pool, line, sizeof(line));
    PARITY_RESULT("cuMemFreeAsync/exporter-after-importer/after", "%s", line);
    send_byte(to_child[1], 'X');
    PARITY_CHECK(waitpid(pid, &status, 0) == pid);
    PARITY_RESULT("cuMemPoolImportFromShareableHandle/child/exit", "%d",
                  WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    close(to_child[1]);
    close(from_child[0]);
    close(fd);

    PARITY_SECTION("cuMemPoolDestroy/imported/own-process") {
        rc = imported != nullptr ? mc_mem_pool_destroy(imported) : MC_EINVAL;
    }

    PARITY_RESULT("cuMemPoolDestroy/imported/own-process", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemPoolDestroy/exporter") {
        rc = mc_mem_pool_destroy(exp_pool);
    }

    PARITY_RESULT("cuMemPoolDestroy/exporter", "%s", parity_mc_status(rc));

    /* An imported pool's MAX_POOL_SIZE when the exporter had a maximum size of 80 MiB. */
    {
        mc_mem_pool_t *small = nullptr;
        mc_mem_pool_t *small_imported = nullptr;
        int small_fd = -1;

        props = props_of(MC_MEM_HANDLE_POSIX_FD, MIB(80));
        PARITY_CHECK(mc_mem_pool_create(ctx, &props, &small) == MC_OK);
        fields_result("cuMemPoolCreate/max-80MiB/fields", small);
        PARITY_CHECK(mc_mem_pool_export(small, 0, &small_fd) == MC_OK);
        PARITY_SECTION("cuMemPoolImportFromShareableHandle/max-80MiB") {
            rc = mc_mem_pool_import(ctx, small_fd, 0, &small_imported);
        }

        PARITY_RESULT("cuMemPoolImportFromShareableHandle/max-80MiB", "%s", parity_mc_status(rc));
        if (rc == MC_OK) {
            fields_result("cuMemPoolGetAttribute/imported/max-80MiB/fields", small_imported);
            PARITY_CHECK(mc_mem_pool_destroy(small_imported) == MC_OK);
        }

        close(small_fd);
        PARITY_CHECK(mc_mem_pool_destroy(small) == MC_OK);
    }

    PARITY_CHECK(mc_free(ctx, x) == MC_OK);
    PARITY_CHECK(mc_free(ctx, y) == MC_OK);
    for (int i = 0; i < 3; i++) {
        PARITY_CHECK(mc_free(ctx, pat[i]) == MC_OK);
    }

    PARITY_CHECK(mc_stream_destroy(ctx, s1) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, s2) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
