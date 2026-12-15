/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pool_import_size.mc.c — mem_pool_import_size.c against libmc.
 *
 *   cuMemPoolCreate                     ->  mc_mem_pool_create
 *   cuMemAllocFromPoolAsync, cuMemFreeAsync
 *                                       ->  mc_malloc_from_pool_async, mc_free_async
 *   cuMemPoolExportToShareableHandle    ->  mc_mem_pool_export
 *   cuMemPoolImportFromShareableHandle  ->  mc_mem_pool_import
 *   cuMemPoolExportPointer / ImportPointer
 *                                       ->  mc_mem_pool_export_pointer / import_pointer
 *
 * The importer is this binary run again, given the pool's fd and two
 * pointers' export data; its sections end "/child", the exporter's "/self".
 * "held" sections import while the same pointer is imported, "near" ones
 * while another 1000-byte pointer of the same chunk is.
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

#define SIZE_WORD 4 /* the export data's requested size */

static const uint64_t sizes[] = {1000, 999, 1, 0, 1001, 1024, 1025};
static const uint64_t self_sizes[] = {1000, 1001, 1024, 1025, 999, 1, 0};

static void parse_share(mc_mem_pool_ptr_export_t *share, const char *hex) {
    for (size_t i = 0; i < sizeof(share->reserved); i++) {
        unsigned int byte;

        PARITY_CHECK(sscanf(hex + 2 * i, "%2x", &byte) == 1);
        share->reserved[i] = (unsigned char)byte;
    }
}

static void format_share(char *hex, const mc_mem_pool_ptr_export_t *share) {
    for (size_t i = 0; i < sizeof(share->reserved); i++) {
        snprintf(hex + 2 * i, 3, "%02x", share->reserved[i]);
    }
}

static mc_status_t import_one(void **q, mc_mem_pool_t *imported,
                              const mc_mem_pool_ptr_export_t *share, uint64_t size,
                              const char *label) {
    mc_mem_pool_ptr_export_t d = *share;
    mc_status_t rc;

    memcpy(&d.reserved[SIZE_WORD * sizeof(uint64_t)], &size, sizeof(uint64_t));
    PARITY_SECTION(label) {
        rc = mc_mem_pool_import_pointer(imported, &d, q);
    }

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    return rc;
}

static void free_one(mc_ctx_t *ctx, void *q, mc_stream_t *s, const char *label) {
    mc_status_t rc;

    PARITY_SECTION(label) {
        rc = mc_free_async(ctx, q, s);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

/* Import `share` with each size in turn and free each import. */
static void import_sizes(mc_ctx_t *ctx, mc_mem_pool_t *imported, mc_stream_t *s,
                         const mc_mem_pool_ptr_export_t *share, const uint64_t *list, size_t n,
                         const char *who) {
    for (size_t i = 0; i < n; i++) {
        void *q = nullptr;
        char label[96];

        snprintf(label, sizeof(label), "cuMemPoolImportPointer/size/%llu/%s",
                 (unsigned long long)list[i], who);
        if (import_one(&q, imported, share, list[i], label) == MC_OK) {
            snprintf(label, sizeof(label), "cuMemFreeAsync/imported/size/%llu/%s",
                     (unsigned long long)list[i], who);
            free_one(ctx, q, s, label);
        }
    }
}

/* A size of 0 imported while `holding` (the same pointer, or another in its
 * chunk) is imported; then the frees: the size-0 pointer twice, the holder,
 * and a later import of the same pointer, of size 1001. */
static void held(mc_ctx_t *ctx, mc_mem_pool_t *imported, mc_stream_t *s,
                 const mc_mem_pool_ptr_export_t *share, const mc_mem_pool_ptr_export_t *holding,
                 const char *how, const char *who) {
    void *holder = nullptr;
    void *zero = nullptr;
    void *later = nullptr;
    char label[96];

    snprintf(label, sizeof(label), "cuMemPoolImportPointer/%s/holder/%s", how, who);
    PARITY_CHECK(import_one(&holder, imported, holding, 1000, label) == MC_OK);
    snprintf(label, sizeof(label), "cuMemPoolImportPointer/%s/size/0/%s", how, who);
    if (import_one(&zero, imported, share, 0, label) == MC_OK) {
        snprintf(label, sizeof(label), "cuMemFreeAsync/%s/size/0/%s", how, who);
        free_one(ctx, zero, s, label);
        snprintf(label, sizeof(label), "cuMemFreeAsync/%s/size/0/again/%s", how, who);
        free_one(ctx, zero, s, label);
    }

    snprintf(label, sizeof(label), "cuMemFreeAsync/%s/holder/%s", how, who);
    free_one(ctx, holder, s, label);
    snprintf(label, sizeof(label), "cuMemPoolImportPointer/%s/later/%s", how, who);
    if (import_one(&later, imported, share, 1001, label) == MC_OK) {
        snprintf(label, sizeof(label), "cuMemFreeAsync/%s/later/%s", how, who);
        free_one(ctx, later, s, label);
    }
}

static int child(const char *fd_arg, const char *share_arg, const char *near_arg) {
    mc_ctx_t *ctx;
    mc_stream_t *s;
    mc_mem_pool_t *imported;
    mc_mem_pool_ptr_export_t share;
    mc_mem_pool_ptr_export_t near;

    parse_share(&share, share_arg);
    parse_share(&near, near_arg);
    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_mem_pool_import(ctx, atoi(fd_arg), 0, &imported) == MC_OK);
    import_sizes(ctx, imported, s, &share, sizes, sizeof(sizes) / sizeof(sizes[0]), "child");
    held(ctx, imported, s, &share, &share, "held", "child");
    held(ctx, imported, s, &share, &near, "near", "child");
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}

int main(int argc, char **argv) {
    mc_ctx_t *ctx;
    mc_stream_t *s;
    mc_mem_pool_t *pool;
    mc_mem_pool_props_t pp = {.handle_types = MC_MEM_HANDLE_POSIX_FD};
    mc_mem_pool_t *self;
    mc_mem_pool_ptr_export_t share;
    mc_mem_pool_ptr_export_t near;
    void *p = nullptr;
    void *p2 = nullptr;
    char fd_arg[16];
    char share_arg[2 * sizeof(share.reserved) + 1];
    char near_arg[2 * sizeof(near.reserved) + 1];
    int fd = -1;
    int inherited;
    int status = 0;
    pid_t pid;

    if (argc == 5 && strcmp(argv[1], "import") == 0) {
        return child(argv[2], argv[3], argv[4]);
    }

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_mem_pool_create(ctx, &pp, &pool) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, 1000, s, &p) == MC_OK);
    PARITY_CHECK(mc_malloc_from_pool_async(pool, 1000, s, &p2) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_CHECK(mc_mem_pool_export(pool, 0, &fd) == MC_OK);
    PARITY_CHECK(mc_mem_pool_export_pointer(ctx, p, &share) == MC_OK);
    PARITY_CHECK(mc_mem_pool_export_pointer(ctx, p2, &near) == MC_OK);

    inherited = dup(fd); /* without FD_CLOEXEC, so it survives the exec */
    PARITY_CHECK(inherited >= 0);
    snprintf(fd_arg, sizeof(fd_arg), "%d", inherited);
    format_share(share_arg, &share);
    format_share(near_arg, &near);
    fflush(stdout);
    pid = fork();
    PARITY_CHECK(pid >= 0);
    if (pid == 0) {
        execl("/proc/self/exe", "mem_pool_import_size", "import", fd_arg, share_arg, near_arg,
              (char *)nullptr);
        _exit(127);
    }

    close(inherited);
    PARITY_CHECK(waitpid(pid, &status, 0) == pid);
    PARITY_RESULT("cuMemPoolImportPointer/child/exit", "%d",
                  WIFEXITED(status) ? WEXITSTATUS(status) : -1);

    PARITY_CHECK(mc_mem_pool_import(ctx, fd, 0, &self) == MC_OK);
    import_sizes(ctx, self, s, &share, self_sizes, sizeof(self_sizes) / sizeof(self_sizes[0]),
                 "self");
    held(ctx, self, s, &share, &share, "held", "self");
    held(ctx, self, s, &share, &near, "near", "self");
    PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    PARITY_CHECK(mc_free_async(ctx, p2, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
