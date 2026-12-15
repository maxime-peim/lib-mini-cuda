/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * fault_prefetch.c — libmc's twin of fault_prefetch.c: a prefetch on a
 * stream whose kernel faults the GPU (`store`, an MMU fault), each case in a
 * child process.  The stream's cell is read through the tracer's record of
 * each UVM_MIGRATE (migrate_hook.h).
 *
 *   cuMemPrefetchAsync   ->  mc_mem_prefetch
 *   cuLaunchKernel       ->  mc_launch_kernel
 *   cuStreamSynchronize  ->  mc_stream_synchronize
 *   cuStreamQuery        ->  mc_stream_query
 */
#define _GNU_SOURCE /* gettid: who made a UVM_MIGRATE */

#define _POSIX_C_SOURCE 200809L

#include "migrate_hook.h"
#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <fault_cubins.h> /* generated per architecture (tests/CMakeLists.txt) */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MIB(n) ((size_t)(n) << 20)
#define SETTLE_US 2000000.0

static mc_ctx_t *ctx;

static double now_us(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static mc_status_t prefetch(void *p, size_t n, mc_stream_t *s) {
    mc_mem_location_t loc = {.type = MC_MEM_LOCATION_TYPE_DEVICE, .id = 0};

    return mc_mem_prefetch(ctx, p, n, loc, s);
}

/* The UVM_MIGRATE calls since `before`: how many, and the last one's status,
 * maker and cell. */
static const char *calls_since(int before, char *buf, size_t len) {
    char cell[24];
    int n = migrate_count();
    migrate_call_t c;

    if (n == before) {
        snprintf(buf, len, "no UVM_MIGRATE");
        return buf;
    }

    c = migrate_call(n - 1);
    snprintf(buf, len, "%d UVM_MIGRATE, last status 0x%x by %s, cell %s", n - before, c.status,
             migrate_by(c), migrate_cell_vs_payload(c, cell, sizeof(cell)));
    return buf;
}

static void child(const char *which) {
    char label[96];
    char made[128];
    mc_module_t *mod;
    mc_function_t *f;
    mc_stream_t *s;
    void *big;
    void *tiny;
    unsigned *bad = (unsigned *)(uintptr_t)0x1000;
    void *args[] = {&bad};
    mc_status_t launch = MC_OK;
    mc_status_t rc = MC_OK;
    mc_status_t sync;
    mc_status_t q;
    double t0;
    int before;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    PARITY_CHECK(mc_module_load_data(ctx, PARITY_CUBIN(ctx, fault), &mod) == MC_OK);
    PARITY_CHECK(mc_module_get_function(mod, "store", &f) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(ctx, MIB(64), &big) == MC_OK && big != nullptr);
    PARITY_CHECK(mc_malloc_managed(ctx, 4096, &tiny) == MC_OK && tiny != nullptr);
    PARITY_CHECK(prefetch(tiny, 4096, s) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    for (size_t off = 0; off < MIB(64); off += 4096) {
        ((volatile char *)big)[off] = 1; /* on the CPU, so the migration has work */
    }

    snprintf(label, sizeof(label), "cuMemPrefetchAsync/fault-store/%s", which);
    before = migrate_count();
    if (strcmp(which, "after-fault") == 0) {
        launch = mc_launch_kernel(f, 1, 1, 1, 1, 1, 1, 0, s, args);
        sync = mc_stream_synchronize(ctx, s);
        PARITY_SECTION(label) {
            rc = prefetch(tiny, 4096, s);
        }
    } else if (strcmp(which, "behind-fault") == 0) {
        PARITY_SECTION(label) {
            launch = mc_launch_kernel(f, 1, 1, 1, 1, 1, 1, 0, s, args);
            rc = prefetch(tiny, 4096, s);
        }

        sync = mc_stream_synchronize(ctx, s);
    } else {
        PARITY_SECTION(label) {
            rc = prefetch(big, MIB(64), s);
            launch = mc_launch_kernel(f, 1, 1, 1, 1, 1, 1, 0, s, args);
        }

        sync = mc_stream_synchronize(ctx, s);
    }

    t0 = now_us();
    while (now_us() - t0 < SETTLE_US) {
        /* anything libmc's worker would still make */
    }

    q = mc_stream_query(ctx, s);
    PARITY_RESULT(label, "launch %s; prefetch %s; synchronize %s; query %s; %s",
                  parity_mc_status(launch), parity_mc_status(rc), parity_mc_status(sync),
                  parity_mc_status(q), calls_since(before, made, sizeof(made)));
}

int main(void) {
    static const char *const cases[] = {"after-fault", "behind-fault", "in-flight"};

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int status = 0;
        pid_t pid;

        fflush(stdout);
        pid = fork();
        PARITY_CHECK(pid >= 0);
        if (pid == 0) {
            child(cases[i]);
            fflush(stdout);
            _exit(0);
        }

        PARITY_CHECK(waitpid(pid, &status, 0) == pid);
        PARITY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }

    return 0;
}
