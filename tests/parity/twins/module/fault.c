/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * fault.mc.c — fault.c against libmc, each kind of fault in a child process.
 * libmc logs the GPU's error code (the notifier's info32) when it sees one.
 *
 *   cuLaunchKernel       ->  mc_launch_kernel
 *   cuStreamSynchronize  ->  mc_stream_synchronize
 *   cuStreamQuery        ->  mc_stream_query
 *   cuMemAlloc           ->  mc_malloc_device(..., ...)
 *   cuStreamCreate       ->  mc_stream_create
 *   cuMemcpyDtoDAsync    ->  mc_memcpy_async
 *   cuMemFree            ->  mc_free
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <fault_cubins.h> /* generated per architecture (tests/CMakeLists.txt) */
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static void result(const char *call, const char *name, mc_status_t rc) {
    char label[96];

    snprintf(label, sizeof(label), "cuLaunchKernel/fault-%s/%s", name, call);
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

static void child(const char *name) {
    mc_ctx_t *ctx;
    mc_module_t *mod;
    mc_function_t *f;
    mc_stream_t *s;
    mc_stream_t *s2;
    char *buf;
    void *more;
    unsigned *bad = (unsigned *)(uintptr_t)0x1000;
    void *store_args[] = {&bad};
    char *out;
    void *misaligned_args[] = {&buf, &out};
    void **args = name[0] == 's' ? store_args : name[0] == 'm' ? misaligned_args : nullptr;
    mc_status_t rc;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_module_load_data(ctx, PARITY_CUBIN(ctx, fault), &mod) == MC_OK);
    PARITY_CHECK(mc_module_get_function(mod, name, &f) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, 4096, (void **)&buf) == MC_OK);
    out = buf + 64;

    rc = mc_launch_kernel(f, 1, 1, 1, 1, 1, 1, 0, s, args);
    result("launch", name, rc);
    rc = mc_stream_synchronize(ctx, s);
    result("synchronize", name, rc);
    rc = mc_stream_query(ctx, s);
    result("query-after", name, rc);
    rc = mc_malloc_device(ctx, 4096, &more);
    result("alloc-after", name, rc);
    rc = mc_stream_create(ctx, &s2);
    result("stream-create-after", name, rc);
    rc = mc_memcpy_async(ctx, buf + 2048, buf, 64, s);
    result("copy-behind", name, rc);
    rc = mc_stream_synchronize(ctx, s);
    result("copy-behind-synchronize", name, rc);
    rc = mc_free(ctx, buf);
    result("free-after", name, rc);
}

int main(void) {
    static const char *const kinds[] = {"store", "trap", "misaligned"};

    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        int status = 0;
        pid_t pid;

        fflush(stdout);
        pid = fork();
        PARITY_CHECK(pid >= 0);
        if (pid == 0) {
            child(kinds[i]);
            fflush(stdout);
            _exit(0);
        }

        PARITY_CHECK(waitpid(pid, &status, 0) == pid);
        PARITY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }

    return 0;
}
