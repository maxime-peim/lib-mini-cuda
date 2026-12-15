/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream_claims.c — libmc's twin of libcuda-research's probes/stream/stream_claims.c, with
 * the same labels.
 *
 *   cuDevicePrimaryCtxRetain/SetFlags  ->  mc_device_primary_ctx_retain/set_flags
 *   cuMemsetD32Async                   ->  mc_memcpy_async from a filled host buffer (libmc
 *                                          has no memset), as the event and wait twins
 *   cuStreamWaitEvent(.., CU_EVENT_WAIT_EXTERNAL)  not run: mc_stream_wait_event takes no
 *                                          flags (the card's entry)
 *
 * The probe's hang cases (wait32_never, wait64_never, batch_never, callback_sync_self) run
 * here as the harness runs them, each in a child process of its own with a 10 s alarm,
 * forked before the parent touches libmc; the parent prints `killed by <signal>` for a child
 * a signal ended, as research's export does.  The probe's other per-process cases
 * (ctx_blocking_sync, oom_rlimit, wait32_cyclic, wait64_cyclic) run in the main process.
 * ctx_blocking_sync runs first, as it must set the primary context's flags before the context is
 * built; oom_rlimit runs last, as the limit stays.  The cyclic waits run under a 30 s alarm: a wait
 * that never passed would end the twin rather than hang the check.
 */

#define _GNU_SOURCE

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FILL_BYTES (256u << 20)
#define CU_CTX_SCHED_BLOCKING_SYNC 0x4u

static double wall_ms(void) {
    struct timespec ts;

    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static double cpu_ms(void) {
    struct rusage ru;

    getrusage(RUSAGE_SELF, &ru);
    return (double)(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1e3 +
           (double)(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e3;
}

static size_t vm_size(void) {
    unsigned long pages = 0;
    FILE *f = fopen("/proc/self/statm", "r");

    PARITY_CHECK(f != nullptr && fscanf(f, "%lu", &pages) == 1);
    fclose(f);
    return pages * (size_t)sysconf(_SC_PAGESIZE);
}

static const char *ready(mc_status_t rc) {
    return rc == MC_OK ? "complete" : rc == MC_ENOTREADY ? "pending" : parity_mc_status(rc);
}

/* The probe's memset of `n` bytes to `v`: a copy from `host`, filled first. */
static void fill(mc_ctx_t *ctx, void *dst, uint32_t *host, uint32_t v, size_t n, mc_stream_t *s) {
    for (size_t k = 0; k < n / 4; k++) {
        host[k] = v;
    }

    PARITY_CHECK(mc_memcpy_async(ctx, dst, host, n, s) == MC_OK);
}

static mc_ctx_t *cb_ctx;
static mc_stream_t *cb_stream;
static uint32_t um_seen;

static void read_managed(void *data) {
    um_seen = ((volatile uint32_t *)data)[1023];
}

static void read_managed_cb(mc_stream_t *st, mc_status_t status, void *data) {
    (void)st;
    (void)status;
    um_seen = ((volatile uint32_t *)data)[1023];
}

static void sync_self_cb(mc_stream_t *st, mc_status_t status, void *data) {
    (void)st;
    (void)status;
    (void)data;
    PARITY_RESULT("cuStreamAddCallback/sync_self", "%s",
                  parity_mc_status(mc_stream_synchronize(cb_ctx, cb_stream)));
    fflush(stdout);
}

/* One hang case in a child: its own context, a stream and a zeroed cell. */
static void hang_case(const char *label, int which) {
    pid_t pid;
    int st = 0;

    /* Nothing buffered for the child to print again. */
    fflush(stdout);
    pid = fork();

    PARITY_CHECK(pid >= 0);
    if (pid == 0) {
        mc_ctx_t *ctx;
        mc_stream_t *s;
        void *cell;
        mc_status_t rc = MC_OK;

        alarm(10);
        PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
        PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &s) == MC_OK);
        PARITY_CHECK(mc_malloc_device(ctx, 8, &cell) == MC_OK);
        PARITY_CHECK(mc_stream_write_value64(ctx, s, cell, 0, 0) == MC_OK);
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
        if (which == 0) {
            PARITY_CHECK(mc_stream_wait_value32(ctx, s, cell, 99u, MC_STREAM_WAIT_VALUE_EQ) ==
                         MC_OK);
        } else if (which == 1) {
            PARITY_CHECK(mc_stream_wait_value64(ctx, s, cell, 99ull, MC_STREAM_WAIT_VALUE_EQ) ==
                         MC_OK);
        } else if (which == 2) {
            mc_stream_batch_mem_op_t op;

            memset(&op, 0, sizeof(op));
            op.operation = MC_STREAM_MEM_OP_WAIT_VALUE_32;
            op.addr = cell;
            op.value = 99u;
            op.flags = MC_STREAM_WAIT_VALUE_EQ;
            PARITY_CHECK(mc_stream_batch_mem_op(ctx, s, 1, &op, 0) == MC_OK);
        } else {
            cb_ctx = ctx;
            cb_stream = s;
            PARITY_CHECK(mc_stream_add_callback(ctx, s, sync_self_cb, nullptr, 0) == MC_OK);
        }

        rc = mc_stream_synchronize(ctx, s);
        if (which != 3) {
            PARITY_RESULT(label, "%s", parity_mc_status(rc));
        }

        fflush(stdout);
        _exit(0);
    }

    PARITY_CHECK(waitpid(pid, &st, 0) == pid);
    if (WIFSIGNALED(st)) {
        PARITY_RESULT(label, "killed by SIG%s", sigabbrev_np(WTERMSIG(st)));
    }
}

int main(void) {
    mc_ctx_t *c0 = nullptr;
    mc_ctx_t *c1 = nullptr;
    mc_stream_t *s;
    mc_stream_t *s2;
    mc_stream_t *s1;
    mc_event_t *ev;
    mc_event_t *ev2;
    mc_event_t *ev1;
    void *buf;
    void *cell;
    void *managed;
    uint32_t *host;
    mc_status_t rc;

    fflush(stdout);
    hang_case("cuStreamWaitValue32/never", 0);
    hang_case("cuStreamWaitValue64/never", 1);
    hang_case("cuStreamBatchMemOp/never", 2);
    hang_case("cuStreamAddCallback/sync_self", 3);

    PARITY_CHECK(mc_driver_init(0) == MC_OK);

    /* ctx_blocking_sync: the flag is set before the primary context is built. */
    {
        mc_stream_t *bs;
        double w;
        double c;

        PARITY_CHECK(mc_device_primary_ctx_set_flags(0, CU_CTX_SCHED_BLOCKING_SYNC) == MC_OK);
        PARITY_CHECK(mc_device_primary_ctx_retain(&c0, 0) == MC_OK);
        PARITY_CHECK(mc_stream_create_with_priority(c0, MC_STREAM_NON_BLOCKING, 0, &bs) == MC_OK);
        PARITY_CHECK(mc_malloc_device(c0, FILL_BYTES, &buf) == MC_OK);
        PARITY_CHECK(mc_malloc_host(c0, FILL_BYTES, (void **)&host) == MC_OK);
        fill(c0, buf, host, 9u, FILL_BYTES, bs);
        w = wall_ms();
        c = cpu_ms();
        PARITY_SECTION("cuStreamSynchronize/ctx_blocking_sync") {
            PARITY_CHECK(mc_stream_synchronize(c0, bs) == MC_OK);
        }

        w = wall_ms() - w;
        c = cpu_ms() - c;
        printf("cuStreamSynchronize/ctx_blocking_sync -> wall %.2f ms cpu %.2f ms\n", w, c);
        PARITY_RESULT("cuStreamSynchronize/ctx_blocking_sync", "%s",
                      c * 2 >= w ? "spun" : "yielded");
        PARITY_CHECK(mc_stream_destroy(c0, bs) == MC_OK);
    }

    PARITY_CHECK(mc_device_primary_ctx_retain(&c1, 1) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(c1, MC_STREAM_NON_BLOCKING, 0, &s1) == MC_OK);
    PARITY_CHECK(mc_event_create(c1, &ev1, MC_EVENT_DEFAULT) == MC_OK);
    PARITY_CHECK(mc_event_record(c1, ev1, s1) == MC_OK);
    PARITY_CHECK(mc_stream_synchronize(c1, s1) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(c0, MC_STREAM_NON_BLOCKING, 0, &s) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(c0, MC_STREAM_NON_BLOCKING, 0, &s2) == MC_OK);
    PARITY_CHECK(mc_malloc_device(c0, 8, &cell) == MC_OK);
    fill(c0, cell, host, 0u, 8, s);
    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(c0, 4096, &managed) == MC_OK);

    /* wait32_cyclic, wait64_cyclic */
    alarm(30);
    PARITY_CHECK(mc_stream_write_value32(c0, s, cell, 0x10u, 0) == MC_OK);
    PARITY_SECTION("cuStreamWaitValue32/cyclic_geq") {
        PARITY_CHECK(mc_stream_wait_value32(c0, s, cell, 0xfffffff0u, MC_STREAM_WAIT_VALUE_GEQ) ==
                     MC_OK);
        rc = mc_stream_synchronize(c0, s);
    }

    PARITY_RESULT("cuStreamWaitValue32/cyclic_geq", "%s",
                  rc == MC_OK ? "passed" : parity_mc_status(rc));
    PARITY_CHECK(mc_stream_write_value64(c0, s, cell, 0x10ull, 0) == MC_OK);
    PARITY_SECTION("cuStreamWaitValue64/cyclic_geq") {
        PARITY_CHECK(mc_stream_wait_value64(c0, s, cell, 0xfffffffffffffff0ull,
                                            MC_STREAM_WAIT_VALUE_GEQ) == MC_OK);
        rc = mc_stream_synchronize(c0, s);
    }

    PARITY_RESULT("cuStreamWaitValue64/cyclic_geq", "%s",
                  rc == MC_OK ? "passed" : parity_mc_status(rc));
    alarm(0);

    /* Host functions and callbacks after a write of managed memory (libmc has no memset). */
    fill(c0, managed, host, 0x61u, 4096, s);
    PARITY_SECTION("cuLaunchHostFunc/managed_after_memset") {
        PARITY_CHECK(mc_launch_host_func(c0, s, read_managed, managed) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);
    PARITY_RESULT("cuLaunchHostFunc/managed_after_memset", "fn reads 0x%x", um_seen);
    fill(c0, managed, host, 0x62u, 4096, s);
    PARITY_SECTION("cuStreamAddCallback/managed_after_memset") {
        PARITY_CHECK(mc_stream_add_callback(c0, s, read_managed_cb, managed, 0) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);
    PARITY_RESULT("cuStreamAddCallback/managed_after_memset", "callback reads 0x%x", um_seen);

    /* Never recorded: an empty set of work. */
    PARITY_CHECK(mc_event_create(c0, &ev, MC_EVENT_DISABLE_TIMING) == MC_OK);
    PARITY_CHECK(mc_event_create(c0, &ev2, MC_EVENT_DISABLE_TIMING) == MC_OK);
    PARITY_SECTION("cuEventQuery/unrecorded") {
        rc = mc_event_query(c0, ev);
    }

    PARITY_RESULT("cuEventQuery/unrecorded", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuEventRecord/before_work") {
        PARITY_CHECK(mc_event_record(c0, ev, s) == MC_OK);
    }

    fill(c0, buf, host, 1u, FILL_BYTES, s);
    PARITY_CHECK(mc_event_record(c0, ev2, s) == MC_OK);
    PARITY_RESULT("cuEventRecord/before_work", "%s, the later work %s",
                  ready(mc_event_query(c0, ev)), ready(mc_event_query(c0, ev2)));
    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);

    fill(c0, buf, host, 2u, FILL_BYTES, s);
    PARITY_CHECK(mc_event_record(c0, ev, s) == MC_OK);
    PARITY_CHECK(mc_event_record(c0, ev2, s) == MC_OK);
    PARITY_SECTION("cuEventRecord/rerecord_idle") {
        PARITY_CHECK(mc_event_record(c0, ev, s2) == MC_OK);
    }

    PARITY_RESULT("cuEventRecord/rerecord_idle", "%s, the first capture's work %s",
                  ready(mc_event_query(c0, ev)), ready(mc_event_query(c0, ev2)));
    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);

    {
        mc_event_t *ipc = nullptr;

        PARITY_SECTION("cuEventCreate/interprocess_alone") {
            rc = mc_event_create(c0, &ipc, MC_EVENT_INTERPROCESS);
        }

        PARITY_RESULT("cuEventCreate/interprocess_alone", "%s", parity_mc_status(rc));
        if (rc == MC_OK) {
            PARITY_CHECK(mc_event_destroy(c0, ipc) == MC_OK);
        }
    }

    PARITY_SECTION("cuEventRecordWithFlags/flag_0x8") {
        rc = mc_event_record_with_flags(c0, ev, s, 0x8u);
    }

    PARITY_RESULT("cuEventRecordWithFlags/flag_0x8", "%s", parity_mc_status(rc));

    /* Another context's event and stream; device 0's context is the one named. */
    PARITY_SECTION("cuEventRecord/other_ctx_event") {
        rc = mc_event_record(c0, ev1, s);
    }

    PARITY_RESULT("cuEventRecord/other_ctx_event", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventRecordWithFlags/other_ctx_event") {
        rc = mc_event_record_with_flags(c0, ev1, s, 0);
    }

    PARITY_RESULT("cuEventRecordWithFlags/other_ctx_event", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventRecord/other_ctx_stream") {
        rc = mc_event_record(c0, ev, s1);
    }

    PARITY_RESULT("cuEventRecord/other_ctx_stream", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_event_record(c1, ev1, s1) == MC_OK);
    PARITY_SECTION("cuStreamWaitEvent/other_device_event") {
        rc = mc_stream_wait_event(c0, s, ev1);
    }

    PARITY_RESULT("cuStreamWaitEvent/other_device_event", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);
    PARITY_SECTION("cuStreamCopyAttributes/other_ctx") {
        rc = mc_stream_copy_attributes(c0, s, s1);
    }

    PARITY_RESULT("cuStreamCopyAttributes/other_ctx", "%s", parity_mc_status(rc));

    PARITY_CHECK(mc_event_record(c0, ev, s2) == MC_OK);
    PARITY_SECTION("cuStreamWaitEvent/wait_external") {
        /* not run: mc_stream_wait_event takes no flags */
    }

    PARITY_RESULT("cuStreamWaitEvent/wait_external", "not run");
    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);

    {
        mc_stream_t *doomed;
        mc_event_t *after;
        uint32_t v = 0;

        PARITY_CHECK(mc_stream_create_with_priority(c0, MC_STREAM_NON_BLOCKING, 0, &doomed) ==
                     MC_OK);
        PARITY_CHECK(mc_event_create(c0, &after, MC_EVENT_DISABLE_TIMING) == MC_OK);
        fill(c0, buf, host, 3u, FILL_BYTES, doomed);
        PARITY_CHECK(mc_event_record(c0, after, doomed) == MC_OK);
        PARITY_SECTION("cuStreamDestroy/pending") {
            rc = mc_stream_destroy(c0, doomed);
        }

        PARITY_RESULT("cuStreamDestroy/pending", "%s, its work %s", parity_mc_status(rc),
                      ready(mc_event_query(c0, after)));
        PARITY_CHECK(mc_event_synchronize(c0, after) == MC_OK);
        PARITY_CHECK(mc_memcpy(c0, host, (char *)buf + FILL_BYTES - 4, 4) == MC_OK);
        v = host[0];
        PARITY_RESULT("cuStreamDestroy/pending_work", "last word %u", v);

        fill(c0, buf, host, 4u, FILL_BYTES, s);
        PARITY_CHECK(mc_event_record(c0, ev2, s) == MC_OK);
        PARITY_CHECK(mc_event_record(c0, after, s) == MC_OK);
        PARITY_SECTION("cuEventDestroy/pending") {
            rc = mc_event_destroy(c0, after);
        }

        PARITY_RESULT("cuEventDestroy/pending", "%s, its work %s", parity_mc_status(rc),
                      ready(mc_event_query(c0, ev2)));
        PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);
    }

    PARITY_SECTION("cuStreamAttachMemAsync/managed_length_zero") {
        rc = mc_stream_attach_mem_async(c0, s, managed, 0, MC_STREAM_ATTACH_SINGLE);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/managed_length_zero", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/global") {
        rc = mc_stream_attach_mem_async(c0, s, managed, 0, MC_STREAM_ATTACH_GLOBAL);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/global", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamAttachMemAsync/null_single") {
        rc = mc_stream_attach_mem_async(c0, nullptr, managed, 0, MC_STREAM_ATTACH_SINGLE);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/null_single", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);

    PARITY_SECTION("cuStreamWriteValue32/managed") {
        rc = mc_stream_write_value32(c0, s, managed, 5u, 0);
    }

    PARITY_RESULT("cuStreamWriteValue32/managed", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamWaitValue32/managed") {
        rc = mc_stream_wait_value32(c0, s, managed, 5u, MC_STREAM_WAIT_VALUE_EQ);
    }

    PARITY_RESULT("cuStreamWaitValue32/managed", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);

    /* Managed memory after a query reports the copy done. */
    {
        uint32_t *m = (uint32_t *)managed;

        fill(c0, managed, host, 0x51u, 4096, s);
        rc = mc_stream_query(c0, s);
        while (rc == MC_ENOTREADY) {
            rc = mc_stream_query(c0, s);
        }

        PARITY_RESULT("cuStreamQuery/managed_after_success", "%s, the host reads 0x%x",
                      parity_mc_status(rc), m[1023]);
        fill(c0, managed, host, 0x52u, 4096, s);
        PARITY_CHECK(mc_event_record(c0, ev, s) == MC_OK);
        rc = mc_event_query(c0, ev);
        while (rc == MC_ENOTREADY) {
            rc = mc_event_query(c0, ev);
        }

        PARITY_RESULT("cuEventQuery/managed_after_success", "%s, the host reads 0x%x",
                      parity_mc_status(rc), m[1023]);
    }

    PARITY_SECTION("cuStreamWaitValue64/flush") {
        rc = mc_stream_wait_value64(c0, s, cell, 0,
                                    MC_STREAM_WAIT_VALUE_GEQ | MC_STREAM_WAIT_VALUE_FLUSH);
    }

    PARITY_RESULT("cuStreamWaitValue64/flush", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_stream_synchronize(c0, s) == MC_OK);

    {
        mc_stream_t *a;
        mc_stream_t *b;
        uint64_t ida = 0;
        uint64_t idb = 0;

        PARITY_CHECK(mc_stream_create_with_priority(c0, MC_STREAM_NON_BLOCKING, 0, &a) == MC_OK);
        PARITY_CHECK(mc_stream_get_id(c0, a, &ida) == MC_OK);
        PARITY_CHECK(mc_stream_destroy(c0, a) == MC_OK);
        PARITY_CHECK(mc_stream_create_with_priority(c0, MC_STREAM_NON_BLOCKING, 0, &b) == MC_OK);
        PARITY_SECTION("cuStreamGetId/after_destroy") {
            PARITY_CHECK(mc_stream_get_id(c0, b, &idb) == MC_OK);
        }

        PARITY_RESULT("cuStreamGetId/after_destroy", "%s",
                      idb != ida ? "another id" : "the same id");
        PARITY_CHECK(mc_stream_destroy(c0, b) == MC_OK);
    }

    /* oom_rlimit, last: the limit stays. */
    {
        struct rlimit lim;
        mc_stream_t *made = nullptr;
        mc_event_t *eve = nullptr;
        unsigned flags = 0;
        int prio = 0;
        int dev = 0;
        int k;

        lim.rlim_cur = lim.rlim_max = vm_size();
        PARITY_CHECK(setrlimit(RLIMIT_AS, &lim) == 0);
        for (k = 0, rc = MC_OK; k < 64 && rc == MC_OK; k++) {
            rc = mc_stream_create_with_priority(c0, MC_STREAM_NON_BLOCKING, 0, &made);
        }

        printf("cuStreamCreate/oom_rlimit -> stopped after %d\n", k);
        PARITY_RESULT("cuStreamCreate/oom_rlimit", "%s", parity_mc_status(rc));
        for (k = 0, rc = MC_OK; k < 64 && rc == MC_OK; k++) {
            rc = mc_stream_create_with_priority(c0, MC_STREAM_NON_BLOCKING, 0, &made);
        }

        printf("cuStreamCreateWithPriority/oom_rlimit -> stopped after %d\n", k);
        PARITY_RESULT("cuStreamCreateWithPriority/oom_rlimit", "%s", parity_mc_status(rc));
        for (k = 0, rc = MC_OK; k < 10000 && rc == MC_OK; k++) {
            rc = mc_event_create(c0, &eve, MC_EVENT_DEFAULT);
        }

        printf("cuEventCreate/oom_rlimit -> stopped after %d\n", k);
        PARITY_RESULT("cuEventCreate/oom_rlimit", "%s", parity_mc_status(rc));
        PARITY_RESULT("cuStreamGetFlags/oom_rlimit", "%s",
                      parity_mc_status(mc_stream_get_flags(c0, s, &flags)));
        PARITY_RESULT("cuStreamGetPriority/oom_rlimit", "%s",
                      parity_mc_status(mc_stream_get_priority(c0, s, &prio)));
        PARITY_RESULT("cuStreamGetDevice/oom_rlimit", "%s",
                      parity_mc_status(mc_stream_get_device(c0, s, &dev)));
    }

    return 0;
}
