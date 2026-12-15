/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pool.mc.c — libmc's twin of mem_pool.c: the same sections, made with
 * libmc's nearest calls.
 *
 *   cuMemGetDefaultMemPool               ->  mc_device_mem_pool
 *   cuMemGetMemPool / cuMemSetMemPool    ->  mc_mem_pool_current / _set_current
 *   cuMemPoolCreate / cuMemPoolDestroy   ->  mc_mem_pool_create / _destroy
 *   cuMemAllocFromPoolAsync              ->  mc_malloc_from_pool_async
 *   cuMemAllocAsync / cuMemFreeAsync     ->  mc_malloc_async / mc_free_async
 *   cuMemPoolGetAccess / SetAccess       ->  mc_mem_pool_get_access / _set_access
 *   cuMemPoolExportToShareableHandle     ->  mc_mem_pool_export
 *   cuMemPoolImportFromShareableHandle   ->  mc_mem_pool_import
 *   cuMemPoolExportPointer / ImportPointer -> mc_mem_pool_export_pointer / _import_pointer
 *   cuMemsetD32Async, cuMemcpyDtoH       ->  mc_memcpy_async, mc_memcpy through pinned memory
 *
 * A call that returns a pointer or pool prints the CUDA name libcuda gives
 * for NULL (CUDA_ERROR_OUT_OF_MEMORY where the pool cannot grow).
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MIB(n) ((size_t)(n) << 20)
#define PATTERN 0x5a17c0deU

static mc_ctx_t *ctx;
static mc_mem_pool_t *pool_of[3];
static const char *const pool_name[3] = {"none", "posix-fd", "max-64MiB"};

static unsigned long long attr(mc_mem_pool_t *pool, mc_mem_pool_attr_t a) {
    uint64_t v = 0;

    PARITY_CHECK(mc_mem_pool_get_attribute(pool, a, &v) == MC_OK);
    return (unsigned long long)v;
}

static void show(const char *label, mc_mem_pool_t *pool) {
    PARITY_RESULT(label, "reserved %llu used %llu threshold %llu",
                  attr(pool, MC_MEM_POOL_ATTR_RESERVED_MEM_CURRENT),
                  attr(pool, MC_MEM_POOL_ATTR_USED_MEM_CURRENT),
                  attr(pool, MC_MEM_POOL_ATTR_RELEASE_THRESHOLD));
}

static void *alloc(const char *label, size_t n, int which, mc_stream_t *s) {
    mc_status_t rc;
    void *p = nullptr;

    PARITY_SECTION(label) {
        rc = mc_malloc_from_pool_async(pool_of[which], n, s, &p);
    }

    /* A failed mc_malloc_from_pool_async names its status in the result. */
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    printf("%s -> 0x%llx\n", label, (unsigned long long)(uintptr_t)p);
    return p;
}

static void destroy(const char *label, int which) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_mem_pool_destroy(pool_of[which]);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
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

static uint32_t read_word(void *p) {
    mc_status_t rc;
    void *host = nullptr;
    uint32_t value;

    rc = mc_malloc_host(ctx, sizeof(uint32_t), &host);
    PARITY_CHECK(rc == MC_OK && host != nullptr);
    PARITY_CHECK(mc_memcpy(ctx, host, p, sizeof(uint32_t)) == MC_OK);
    value = *(uint32_t *)host;
    PARITY_CHECK(mc_free(ctx, host) == MC_OK);
    return value;
}

static int child(const char *fd_arg, const char *share_arg, const char *share2_arg) {
    mc_stream_t *stream;
    mc_mem_pool_t *imported;
    mc_mem_pool_ptr_export_t share;
    mc_mem_pool_ptr_export_t share2;
    void *p = nullptr;
    void *p2 = nullptr;
    int fd = atoi(fd_arg);
    mc_status_t rc;

    parse_share(&share, share_arg);
    parse_share(&share2, share2_arg);
    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &stream) == MC_OK);

    PARITY_SECTION("cuMemPoolImportFromShareableHandle/child") {
        rc = mc_mem_pool_import(ctx, fd, 0, &imported);
    }

    PARITY_RESULT("cuMemPoolImportFromShareableHandle/child", "%s", parity_mc_status(rc));
    PARITY_CHECK(imported != nullptr);
    close(fd);

    PARITY_SECTION("cuMemPoolImportPointer/child") {
        rc = mc_mem_pool_import_pointer(imported, &share, &p);
    }

    PARITY_RESULT("cuMemPoolImportPointer/child", "%s", parity_mc_status(rc));
    printf("cuMemPoolImportPointer/child -> 0x%llx\n", (unsigned long long)(uintptr_t)p);
    PARITY_CHECK(p != nullptr);
    PARITY_SECTION("cuMemPoolImportPointer/second/child") {
        rc = mc_mem_pool_import_pointer(imported, &share2, &p2);
    }

    PARITY_RESULT("cuMemPoolImportPointer/second/child", "%s", parity_mc_status(rc));
    printf("cuMemPoolImportPointer/second/child -> 0x%llx\n", (unsigned long long)(uintptr_t)p2);
    PARITY_CHECK(p2 != nullptr);

    PARITY_RESULT("cuMemPoolImportPointer/child/read", "0x%x", read_word(p));
    PARITY_RESULT("cuMemPoolImportPointer/second/child/read", "0x%x", read_word(p2));
    PARITY_CHECK(mc_free_async(ctx, p2, stream) == MC_OK);

    PARITY_SECTION("cuMemFreeAsync/imported/child") {
        rc = mc_free_async(ctx, p, stream);
    }

    PARITY_RESULT("cuMemFreeAsync/imported/child", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamSynchronize/imported-free/child") {
        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    }

    PARITY_SECTION("cuMemPoolDestroy/imported/child") {
        rc = mc_mem_pool_destroy(imported);
    }

    PARITY_RESULT("cuMemPoolDestroy/imported/child", "%s", parity_mc_status(rc));

    PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}

/* Run this binary as the importing process and wait for it. */
static void spawn_importer(int fd, const mc_mem_pool_ptr_export_t *share,
                           const mc_mem_pool_ptr_export_t *share2) {
    char fd_arg[16];
    char share_arg[2 * sizeof(share->reserved) + 1];
    char share2_arg[sizeof(share_arg)];
    int status = 0;
    int inherited = dup(fd); /* without FD_CLOEXEC, so it survives the exec */
    pid_t pid;

    PARITY_CHECK(inherited >= 0);
    snprintf(fd_arg, sizeof(fd_arg), "%d", inherited);
    format_share(share_arg, share);
    format_share(share2_arg, share2);
    printf("export data -> %s\n", share_arg);
    printf("second export data -> %s\n", share2_arg);

    fflush(stdout);
    pid = fork();
    PARITY_CHECK(pid >= 0);
    if (pid == 0) {
        /* MEM_POOL_IMPORTER names the other library's twin, to import across them. */
        const char *importer = getenv("MEM_POOL_IMPORTER");

        execl(importer != nullptr ? importer : "/proc/self/exe", "mem_pool.mc", "import", fd_arg,
              share_arg, share2_arg, (char *)nullptr);
        _exit(127);
    }

    close(inherited);
    PARITY_CHECK(waitpid(pid, &status, 0) == pid);
    PARITY_RESULT("cuMemPoolImportFromShareableHandle/child/exit", "%d",
                  WIFEXITED(status) ? WEXITSTATUS(status) : -1);
}

int main(int argc, char **argv) {
    mc_stream_t *stream;
    mc_mem_pool_t *def_pool;
    mc_mem_pool_t *cur_pool;
    mc_mem_pool_t *imported;
    mc_mem_pool_ptr_export_t share;
    mc_mem_pool_ptr_export_t share2;
    mc_mem_pool_props_t props;
    mc_mem_location_t loc = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};
    mc_mem_access_desc_t access = {.location = loc, .flags = MC_POINTER_ACCESS_READWRITE};
    uint32_t flags = 0;
    void *pattern;
    void *p[3];
    void *q;
    void *second;
    void *cur;
    int fd = -1;
    int fd2 = -1;
    int none_fd = -1;
    mc_status_t rc;
    char label[96];

    if (argc == 5 && strcmp(argv[1], "import") == 0) {
        return child(argv[2], argv[3], argv[4]);
    }

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &stream) == MC_OK);
    rc = mc_device_mem_pool(ctx, &def_pool);
    PARITY_CHECK(def_pool != nullptr);

    PARITY_SECTION("cuMemGetMemPool/initial") {
        rc = mc_mem_pool_current(ctx, &cur_pool);
    }

    PARITY_RESULT("cuMemGetMemPool/initial/is-default", "%d", cur_pool == def_pool);

    for (int i = 0; i < 3; i++) {
        props.handle_types = i == 1 ? MC_MEM_HANDLE_POSIX_FD : MC_MEM_HANDLE_NONE;
        props.max_size = i == 2 ? MIB(64) : 0;
        snprintf(label, sizeof(label), "cuMemPoolCreate/%s", pool_name[i]);
        PARITY_SECTION(label) {
            rc = mc_mem_pool_create(ctx, &props, &pool_of[i]);
        }

        PARITY_CHECK(pool_of[i] != nullptr);
        show(label, pool_of[i]);
    }

    {
        int v[3] = {};

        PARITY_CHECK(mc_mem_pool_get_attribute(pool_of[0],
                                               MC_MEM_POOL_ATTR_REUSE_FOLLOW_EVENT_DEPENDENCIES,
                                               &v[0]) == MC_OK);
        PARITY_CHECK(mc_mem_pool_get_attribute(
                         pool_of[0], MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, &v[1]) == MC_OK);
        PARITY_CHECK(mc_mem_pool_get_attribute(pool_of[0],
                                               MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES,
                                               &v[2]) == MC_OK);
        PARITY_RESULT("cuMemPoolGetAttribute/created/reuse-policies", "%d %d %d", v[0], v[1], v[2]);
    }

    PARITY_SECTION("cuMemPoolGetAccess/device/initial") {
        PARITY_CHECK(mc_mem_pool_get_access(pool_of[0], &loc, &flags) == MC_OK);
    }

    PARITY_RESULT("cuMemPoolGetAccess/device/initial", "0x%x", (unsigned int)flags);

    for (int i = 0; i < 3; i++) {
        snprintf(label, sizeof(label), "cuMemAllocFromPoolAsync/%s/1MiB", pool_name[i]);
        p[i] = alloc(label, MIB(1), i, stream);
    }

    (void)alloc("cuMemAllocFromPoolAsync/max-64MiB/64MiB", MIB(64), 2, stream);
    show("cuMemAllocFromPoolAsync/max-64MiB/after-64MiB", pool_of[2]);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);

    PARITY_SECTION("cuMemFreeAsync/none/1MiB") {
        PARITY_CHECK(mc_free_async(ctx, p[0], stream) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/created-pool-free") {
        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    }

    show("cuMemFreeAsync/none/after-sync", pool_of[0]);

    PARITY_SECTION("cuMemSetMemPool/device/own") {
        PARITY_CHECK(mc_mem_pool_set_current(ctx, pool_of[0]) == MC_OK);
    }

    PARITY_SECTION("cuMemGetMemPool/device/own") {
        rc = mc_mem_pool_current(ctx, &cur_pool);
    }

    PARITY_RESULT("cuMemGetMemPool/device/own/is-none", "%d", cur_pool == pool_of[0]);
    PARITY_SECTION("cuMemAllocAsync/current-own") {
        rc = mc_malloc_async(ctx, MIB(1), stream, &cur);
    }

    PARITY_CHECK(cur != nullptr);
    PARITY_RESULT("cuMemAllocAsync/current-own/address", "%s", cur == p[0] ? "reused" : "distinct");
    printf("cuMemAllocAsync on the set pool -> 0x%llx (none's 1 MiB was 0x%llx)\n",
           (unsigned long long)(uintptr_t)cur, (unsigned long long)(uintptr_t)p[0]);
    show("cuMemAllocAsync/current-own/pool-after", pool_of[0]);
    PARITY_SECTION("cuMemSetMemPool/device/default") {
        PARITY_CHECK(mc_mem_pool_set_current(ctx, def_pool) == MC_OK);
    }

    PARITY_SECTION("cuMemPoolSetAccess/device") {
        PARITY_CHECK(mc_mem_pool_set_access(pool_of[1], &access, 1) == MC_OK);
    }

    PARITY_SECTION("cuMemPoolGetAccess/device") {
        PARITY_CHECK(mc_mem_pool_get_access(pool_of[1], &loc, &flags) == MC_OK);
    }

    PARITY_RESULT("cuMemPoolGetAccess/device/set", "0x%x", (unsigned int)flags);

    PARITY_SECTION("cuMemPoolExportToShareableHandle/posix-fd") {
        PARITY_CHECK(mc_mem_pool_export(pool_of[1], 0, &fd) == MC_OK);
    }

    PARITY_SECTION("cuMemPoolExportToShareableHandle/posix-fd/second") {
        PARITY_CHECK(mc_mem_pool_export(pool_of[1], 0, &fd2) == MC_OK);
    }

    PARITY_SECTION("cuMemPoolExportToShareableHandle/none") {
        rc = mc_mem_pool_export(pool_of[0], 0, &none_fd);
    }

    PARITY_RESULT("cuMemPoolExportToShareableHandle/none", "%s", parity_mc_status(rc));
    printf("exported fds -> %d %d\n", fd, fd2);
    close(fd2);

    second = alloc("cuMemAllocFromPoolAsync/posix-fd/1MiB/second", MIB(1), 1, stream);
    rc = mc_malloc_host(ctx, 2 * sizeof(uint32_t), &pattern);
    PARITY_CHECK(rc == MC_OK && second != nullptr && pattern != nullptr);
    ((uint32_t *)pattern)[0] = PATTERN;
    ((uint32_t *)pattern)[1] = PATTERN + 1;
    PARITY_CHECK(mc_memcpy_async(ctx, p[1], pattern, sizeof(uint32_t), stream) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, second, (uint32_t *)pattern + 1, sizeof(uint32_t), stream) ==
                 MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    PARITY_SECTION("cuMemPoolExportPointer/1MiB") {
        PARITY_CHECK(mc_mem_pool_export_pointer(ctx, p[1], &share) == MC_OK);
    }

    PARITY_SECTION("cuMemPoolExportPointer/1MiB/second") {
        PARITY_CHECK(mc_mem_pool_export_pointer(ctx, second, &share2) == MC_OK);
    }

    spawn_importer(fd, &share, &share2);

    PARITY_SECTION("cuMemPoolImportFromShareableHandle/own-process") {
        rc = mc_mem_pool_import(ctx, fd, 0, &imported);
    }

    PARITY_RESULT("cuMemPoolImportFromShareableHandle/own-process", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuMemPoolImportPointer/own-process") {
        rc = mc_mem_pool_import_pointer(pool_of[1], &share, &q);
    }

    PARITY_RESULT("cuMemPoolImportPointer/own-process", "%s", parity_mc_status(rc));
    close(fd);

    destroy("cuMemPoolDestroy/max-64MiB/live", 2);
    PARITY_CHECK(mc_free_async(ctx, cur, stream) == MC_OK);
    destroy("cuMemPoolDestroy/none/unsynchronized", 0);
    PARITY_CHECK(mc_free_async(ctx, p[1], stream) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, second, stream) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    destroy("cuMemPoolDestroy/posix-fd/synchronized", 1);
    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);

    PARITY_CHECK(mc_free_async(ctx, p[2], stream) == MC_OK);
    PARITY_SECTION("cuStreamSynchronize/destroyed-pool-free") {
        PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
    }

    PARITY_CHECK(mc_free(ctx, pattern) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
