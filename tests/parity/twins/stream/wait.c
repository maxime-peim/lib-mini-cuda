/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * wait.mc.c — libmc's twin of wait.c, with the same labels, for the calls
 * libmc has: stream wait on an event, stream synchronise, timed events on a
 * lone stream, and the stream memory operations.
 *
 *   cuStreamWaitEvent        ->  mc_stream_wait_event
 *   cuStreamSynchronize      ->  mc_stream_synchronize
 *   cuStreamQuery            ->  mc_stream_query
 *   cuEventRecord, cuEventQuery  ->  mc_event_record, mc_event_query
 *   cuStreamWriteValue32/64  ->  mc_stream_write_value32/64
 *   cuStreamWaitValue32/64   ->  mc_stream_wait_value32/64
 *   cuStreamBatchMemOp       ->  mc_stream_batch_mem_op
 *
 * Host functions and callbacks are absent in libmc and show as missing in the diff.  Every libmc
 * event is timed, so the probe's DISABLE_TIMING events are timed here.  The cells are allocated
 * before the first section, as the probe's are; libmc maps a cell's block when it is allocated,
 * where libcuda maps it at its first stream write (libcuda-research stream/memops).
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>

#define FILL_BYTES (64u << 20)

/* Wall and CPU milliseconds, as the probe's. */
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

static void wait_nop_fn(void *data) {
    (void)data;
}

static void wait_nop_cb(mc_stream_t *stream, mc_status_t status, void *data) {
    (void)stream;
    (void)status;
    (void)data;
}

int main(void) {
    mc_status_t rc;
    mc_status_t q;
    mc_ctx_t *ctx;
    mc_stream_t *producer;
    mc_stream_t *consumer;
    mc_event_t *ev;
    mc_event_t *timed;
    void *host;
    void *buf;
    void *cell32;
    void *cell64;
    void *managed;
    mc_stream_batch_mem_op_t ops[2];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &producer) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &consumer) == MC_OK);
    PARITY_CHECK(mc_event_create(ctx, &ev, 0) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, FILL_BYTES, &buf) == MC_OK);
    rc = mc_malloc_host(ctx, FILL_BYTES, &host);
    PARITY_CHECK(rc == MC_OK && buf != nullptr && host != nullptr);
    PARITY_CHECK(mc_malloc_device(ctx, 8, &cell32) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, 8, &cell64) == MC_OK);
    PARITY_CHECK(mc_malloc_managed(ctx, 4096, &managed) == MC_OK);

    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, producer) == MC_OK);
    PARITY_CHECK(mc_event_record(ctx, ev, producer) == MC_OK);
    PARITY_SECTION("cuStreamWaitEvent/pending") {
        PARITY_CHECK(mc_stream_wait_event(ctx, consumer, ev) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/consumer") {
        PARITY_CHECK(mc_stream_synchronize(ctx, consumer) == MC_OK);
    }

    /* The consumer waited for the producer's event: once it is synchronized, the event is too. */
    PARITY_RESULT("cuStreamSynchronize/consumer", "event %s",
                  mc_event_query(ctx, ev) == MC_OK ? "complete" : "pending");

    PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);

    PARITY_SECTION("cuStreamWaitEvent/complete") {
        PARITY_CHECK(mc_stream_wait_event(ctx, consumer, ev) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/consumer_idle") {
        PARITY_CHECK(mc_stream_synchronize(ctx, consumer) == MC_OK);
    }

    /* A stream whose only operation is a wait on a pending event.  The
     * producer's copy stands in for the probe's cuMemsetD32Async. */
    {
        mc_stream_t *lone;
        mc_event_t *after;

        PARITY_CHECK(mc_stream_create(ctx, &lone) == MC_OK);
        PARITY_CHECK(mc_event_create(ctx, &after, 0) == MC_OK);
        PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, producer) == MC_OK);
        PARITY_CHECK(mc_event_record(ctx, ev, producer) == MC_OK);
        PARITY_SECTION("cuStreamWaitEvent/lone") {
            PARITY_CHECK(mc_stream_wait_event(ctx, lone, ev) == MC_OK);
        }

        PARITY_SECTION("cuStreamQuery/lone-pending") {
            q = mc_stream_query(ctx, lone);
        }

        PARITY_RESULT("cuStreamQuery/lone-pending", "%d", (int)q);
        PARITY_SECTION("cuEventRecord/lone-after-wait") {
            PARITY_CHECK(mc_event_record(ctx, after, lone) == MC_OK);
        }

        PARITY_SECTION("cuEventQuery/lone-after-wait") {
            q = mc_event_query(ctx, after);
        }

        PARITY_RESULT("cuEventQuery/lone-after-wait", "%d", (int)q);

        /* The same, with a timed event: its record carries the wait too. */
        PARITY_CHECK(mc_event_create(ctx, &timed, 0) == MC_OK);
        PARITY_SECTION("cuEventRecord/lone-timed-after-wait") {
            PARITY_CHECK(mc_event_record(ctx, timed, lone) == MC_OK);
        }

        PARITY_SECTION("cuEventQuery/lone-timed-after-wait") {
            q = mc_event_query(ctx, timed);
        }

        PARITY_RESULT("cuEventQuery/lone-timed-after-wait", "%d", (int)q);
        PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);
        PARITY_CHECK(mc_event_synchronize(ctx, after) == MC_OK);
        PARITY_CHECK(mc_event_synchronize(ctx, timed) == MC_OK);
        PARITY_CHECK(mc_event_destroy(ctx, timed) == MC_OK);
        PARITY_CHECK(mc_event_destroy(ctx, after) == MC_OK);
        PARITY_CHECK(mc_stream_destroy(ctx, lone) == MC_OK);
    }

    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, producer) == MC_OK);
    double w0 = wall_ms();
    double c0 = cpu_ms();
    PARITY_SECTION("cuStreamSynchronize/pending_spin") {
        PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);
    }

    w0 = wall_ms() - w0;
    c0 = cpu_ms() - c0;
    printf("cuStreamSynchronize/pending_spin -> wall %.2f ms cpu %.2f ms\n", w0, c0);
    PARITY_RESULT("cuStreamSynchronize/pending_spin", "%s",
                  mc_stream_query(ctx, producer) == MC_OK ? "complete" : "pending");
    /* The probe's rule: at least half the wall time on the CPU, the caller spun. */
    PARITY_RESULT("cuStreamSynchronize/pending_spin/cpu", "%s", c0 * 2 >= w0 ? "spun" : "yielded");

    /* The host function and callback run as the probe has them; they do nothing, and the
     * synchronises after them are libmc calls. */
    PARITY_SECTION("cuLaunchHostFunc/first") {
        PARITY_CHECK(mc_launch_host_func(ctx, producer, wait_nop_fn, nullptr) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/after_host_fn") {
        PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);
    }

    PARITY_SECTION("cuLaunchHostFunc/second") {
        PARITY_CHECK(mc_launch_host_func(ctx, producer, wait_nop_fn, nullptr) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/after_host_fn_second") {
        PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);
    }

    PARITY_SECTION("cuStreamAddCallback/first") {
        PARITY_CHECK(mc_stream_add_callback(ctx, producer, wait_nop_cb, nullptr, 0) == MC_OK);
    }

    PARITY_SECTION("cuStreamSynchronize/after_callback") {
        PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue32/cell32") {
        PARITY_CHECK(mc_stream_write_value32(ctx, producer, cell32, 7u,
                                             MC_STREAM_WRITE_VALUE_DEFAULT) == MC_OK);
    }

    PARITY_SECTION("cuStreamWaitValue32/cell32") {
        PARITY_CHECK(mc_stream_wait_value32(ctx, producer, cell32, 7u, MC_STREAM_WAIT_VALUE_EQ) ==
                     MC_OK);
    }

    PARITY_SECTION("cuStreamWriteValue64/cell64") {
        PARITY_CHECK(mc_stream_write_value64(ctx, producer, cell64, 9ull,
                                             MC_STREAM_WRITE_VALUE_DEFAULT) == MC_OK);
    }

    PARITY_SECTION("cuStreamWaitValue64/cell64") {
        PARITY_CHECK(mc_stream_wait_value64(ctx, producer, cell64, 9ull, MC_STREAM_WAIT_VALUE_EQ) ==
                     MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);
    {
        uint32_t v32 = 0;
        uint64_t v64 = 0;

        /* The writes landed, and each wait was met.  libmc's copies take its own host memory,
         * so the values come back through `host`. */
        PARITY_CHECK(mc_memcpy(ctx, host, cell32, 4) == MC_OK);
        v32 = *(uint32_t *)host;
        PARITY_CHECK(mc_memcpy(ctx, host, cell64, 8) == MC_OK);
        v64 = *(uint64_t *)host;
        PARITY_RESULT("cuStreamWriteValue32/cell32", "%u", v32);
        PARITY_RESULT("cuStreamWaitValue32/cell32", "%s",
                      mc_stream_query(ctx, producer) == MC_OK ? "met" : "pending");
        PARITY_RESULT("cuStreamWriteValue64/cell64", "%llu", (unsigned long long)v64);
        PARITY_RESULT("cuStreamWaitValue64/cell64", "%s",
                      mc_stream_query(ctx, producer) == MC_OK ? "met" : "pending");
    }

    /* A batch of one write and one wait. */
    ops[0].operation = MC_STREAM_MEM_OP_WRITE_VALUE_32;
    ops[0].addr = cell32;
    ops[0].value = 11u;
    ops[0].flags = MC_STREAM_WRITE_VALUE_DEFAULT;
    ops[1].operation = MC_STREAM_MEM_OP_WAIT_VALUE_32;
    ops[1].addr = cell32;
    ops[1].value = 11u;
    ops[1].flags = MC_STREAM_WAIT_VALUE_EQ;
    PARITY_SECTION("cuStreamBatchMemOp/write_wait") {
        rc = mc_stream_batch_mem_op(ctx, producer, 2, ops, 0);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);
    PARITY_CHECK(mc_memcpy(ctx, host, cell32, 4) == MC_OK);
    PARITY_RESULT("cuStreamBatchMemOp/write_wait", "%s value %u", parity_mc_status(rc),
                  *(uint32_t *)host);

    PARITY_SECTION("cuStreamAttachMemAsync/managed") {
        rc = mc_stream_attach_mem_async(ctx, producer, managed, 4096, MC_STREAM_ATTACH_SINGLE);
    }

    PARITY_RESULT("cuStreamAttachMemAsync/managed", "%s", parity_mc_status(rc));

    PARITY_CHECK(mc_stream_synchronize(ctx, producer) == MC_OK);

    PARITY_CHECK(mc_stream_destroy(ctx, consumer) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, producer) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, ev) == MC_OK);
    PARITY_CHECK(mc_free(ctx, managed) == MC_OK);
    PARITY_CHECK(mc_free(ctx, cell64) == MC_OK);
    PARITY_CHECK(mc_free(ctx, cell32) == MC_OK);
    PARITY_CHECK(mc_free(ctx, host) == MC_OK);
    PARITY_CHECK(mc_free(ctx, buf) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
