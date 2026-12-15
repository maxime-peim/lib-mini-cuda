/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * event.mc.c — libmc's twin of event.c, with the same labels.
 *
 *   cuEventCreate            ->  mc_event_create (flags as the probe's)
 *   cuEventRecord            ->  mc_event_record
 *   cuEventRecordWithFlags   ->  mc_event_record_with_flags
 *   cuEventQuery             ->  mc_event_query
 *   cuEventSynchronize       ->  mc_event_synchronize
 *   cuEventElapsedTime       ->  mc_event_elapsed_time
 *   cuEventDestroy           ->  mc_event_destroy
 *
 * libmc has no interprocess events, so that section runs empty and shows as a
 * gap; DISABLE_TIMING is libmc's flag too.  The 256 MiB
 * fill of the probe is a 256 MiB copy here, with the same ordering.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>

#define FILL_BYTES (256u << 20)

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

/* The probe's rule: a wait that used at least half its wall time on the CPU spun. */
static const char *spin(double wall, double cpu) {
    return cpu * 2 >= wall ? "spun" : "yielded";
}

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *stream;
    mc_event_t *ev_default;
    mc_event_t *ev_default2;
    mc_event_t *ev_blocking;
    mc_event_t *ev_interproc = nullptr;
    mc_event_t *ev_unknown = nullptr;
    mc_event_t *ev_notiming;
    mc_event_t *ev_start;
    mc_event_t *ev_stop;
    mc_event_t *ev_unrec1;
    mc_event_t *ev_unrec2;
    mc_event_t *ev_pend_start;
    mc_event_t *ev_pend_stop;
    void *host;
    void *buf;
    mc_status_t rc;
    float ms;
    float ms2 = 0.0f;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &stream) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, FILL_BYTES, &buf) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, FILL_BYTES, &host) == MC_OK);
    PARITY_CHECK(buf != nullptr && host != nullptr);

    PARITY_SECTION("cuEventCreate/default/first") {
        PARITY_CHECK(mc_event_create(ctx, &ev_default, 0) == MC_OK);
    }

    PARITY_RESULT("cuEventCreate/default/first", "%s", ev_default != nullptr ? "created" : "null");

    PARITY_SECTION("cuEventCreate/default/second") {
        PARITY_CHECK(mc_event_create(ctx, &ev_default2, 0) == MC_OK);
    }

    PARITY_SECTION("cuEventCreate/disable_timing") {
        PARITY_CHECK(mc_event_create(ctx, &ev_notiming, MC_EVENT_DISABLE_TIMING) == MC_OK);
    }

    PARITY_SECTION("cuEventCreate/blocking_sync") {
        PARITY_CHECK(mc_event_create(ctx, &ev_blocking,
                                     MC_EVENT_BLOCKING_SYNC | MC_EVENT_DISABLE_TIMING) == MC_OK);
    }

    PARITY_RESULT("cuEventCreate/blocking_sync", "%s", ev_blocking != nullptr ? "created" : "null");

    PARITY_SECTION("cuEventCreate/unknown_flag") {
        rc = mc_event_create(ctx, &ev_unknown, 0x8u);
    }

    PARITY_RESULT("cuEventCreate/unknown_flag", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventCreate/interprocess") {
        /* libmc refuses interprocess events (MC_EUNSUPPORTED): the call runs, the gap is on the
         * card */
        rc = mc_event_create(ctx, &ev_interproc, MC_EVENT_INTERPROCESS | MC_EVENT_DISABLE_TIMING);
    }

    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, stream) == MC_OK);
    PARITY_SECTION("cuEventRecord/first") {
        PARITY_CHECK(mc_event_record(ctx, ev_default, stream) == MC_OK);
    }

    PARITY_SECTION("cuEventQuery/pending") {
        rc = mc_event_query(ctx, ev_default);
    }

    PARITY_RESULT("cuEventQuery/pending", "%s", parity_mc_status(rc));
    double w1 = wall_ms();
    double c1 = cpu_ms();
    PARITY_SECTION("cuEventSynchronize/default") {
        PARITY_CHECK(mc_event_synchronize(ctx, ev_default) == MC_OK);
    }

    w1 = wall_ms() - w1;
    c1 = cpu_ms() - c1;
    printf("cuEventSynchronize/default -> wall %.2f ms cpu %.2f ms\n", w1, c1);
    PARITY_RESULT("cuEventSynchronize/default", "%s",
                  mc_event_query(ctx, ev_default) == MC_OK ? "complete" : "pending");
    PARITY_RESULT("cuEventSynchronize/default/cpu", "%s", spin(w1, c1));

    PARITY_SECTION("cuEventQuery/done") {
        PARITY_CHECK(mc_event_query(ctx, ev_default) == MC_OK);
    }

    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, stream) == MC_OK);
    PARITY_SECTION("cuEventRecord/second") {
        PARITY_CHECK(mc_event_record(ctx, ev_default2, stream) == MC_OK);
    }

    PARITY_SECTION("cuEventRecordWithFlags/default") {
        rc = mc_event_record_with_flags(ctx, ev_notiming, stream, MC_EVENT_RECORD_DEFAULT);
    }

    PARITY_RESULT("cuEventRecordWithFlags/default", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuEventRecordWithFlags/external") {
        rc = mc_event_record_with_flags(ctx, ev_notiming, stream, MC_EVENT_RECORD_EXTERNAL);
    }

    PARITY_RESULT("cuEventRecordWithFlags/external", "%s", parity_mc_status(rc));
    double w0 = wall_ms();
    double c0 = cpu_ms();
    PARITY_SECTION("cuEventSynchronize/blocking_sync") {
        PARITY_CHECK(mc_event_record(ctx, ev_blocking, stream) == MC_OK);
        PARITY_CHECK(mc_event_synchronize(ctx, ev_blocking) == MC_OK);
    }

    w0 = wall_ms() - w0;
    c0 = cpu_ms() - c0;
    printf("cuEventSynchronize/blocking_sync -> wall %.2f ms cpu %.2f ms\n", w0, c0);
    PARITY_RESULT("cuEventSynchronize/blocking_sync", "%s",
                  mc_event_query(ctx, ev_blocking) == MC_OK ? "complete" : "pending");
    PARITY_RESULT("cuEventSynchronize/blocking_sync/cpu", "%s", spin(w0, c0));

    /* Timing: two events around one fill. */
    PARITY_CHECK(mc_event_create(ctx, &ev_start, 0) == MC_OK);
    PARITY_CHECK(mc_event_create(ctx, &ev_stop, 0) == MC_OK);
    PARITY_CHECK(mc_event_record(ctx, ev_start, stream) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, stream) == MC_OK);
    PARITY_CHECK(mc_event_record(ctx, ev_stop, stream) == MC_OK);
    PARITY_SECTION("cuEventSynchronize/timing") {
        PARITY_CHECK(mc_event_synchronize(ctx, ev_stop) == MC_OK);
    }

    PARITY_SECTION("cuEventElapsedTime/first") {
        PARITY_CHECK(mc_event_elapsed_time(ctx, &ms, ev_start, ev_stop) == MC_OK);
    }

    printf("cuEventElapsedTime/first -> %.3f ms\n", ms);
    PARITY_RESULT("cuEventElapsedTime/first", "%s", ms > 0.0f ? "positive" : "not positive");
    PARITY_SECTION("cuEventElapsedTime/second") {
        PARITY_CHECK(mc_event_elapsed_time(ctx, &ms, ev_start, ev_stop) == MC_OK);
    }

    printf("cuEventElapsedTime/second -> %.3f ms\n", ms);

    /* Elapsed time on events that cannot be timed.  libmc has no event without
     * timing, so the disable-timing one below is a gap. */
    PARITY_CHECK(mc_event_create(ctx, &ev_unrec1, 0) == MC_OK);
    PARITY_CHECK(mc_event_create(ctx, &ev_unrec2, 0) == MC_OK);
    PARITY_SECTION("cuEventElapsedTime/unrecorded") {
        rc = mc_event_elapsed_time(ctx, &ms2, ev_unrec1, ev_unrec2);
    }

    PARITY_RESULT("cuEventElapsedTime/unrecorded", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventElapsedTime/one_unrecorded") {
        rc = mc_event_elapsed_time(ctx, &ms2, ev_default, ev_unrec1);
    }

    PARITY_RESULT("cuEventElapsedTime/one_unrecorded", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventElapsedTime/disable_timing") {
        rc = mc_event_elapsed_time(ctx, &ms2, ev_default, ev_notiming);
    }

    PARITY_RESULT("cuEventElapsedTime/disable_timing", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuEventElapsedTime/null_start") {
        rc = mc_event_elapsed_time(ctx, &ms2, nullptr, ev_default);
    }

    PARITY_RESULT("cuEventElapsedTime/null_start", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventElapsedTime/null_out") {
        rc = mc_event_elapsed_time(ctx, nullptr, ev_default, ev_default2);
    }

    PARITY_RESULT("cuEventElapsedTime/null_out", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuEventElapsedTime/null_end") {
        rc = mc_event_elapsed_time(ctx, &ms2, ev_default, nullptr);
    }

    PARITY_RESULT("cuEventElapsedTime/null_end", "%s", parity_mc_status(rc));

    /* A pair whose second event sits behind a long copy: not ready. */
    PARITY_CHECK(mc_event_create(ctx, &ev_pend_start, 0) == MC_OK);
    PARITY_CHECK(mc_event_create(ctx, &ev_pend_stop, 0) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, stream) == MC_OK);
    PARITY_CHECK(mc_event_record(ctx, ev_pend_start, stream) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, stream) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, stream) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, stream) == MC_OK);
    PARITY_CHECK(mc_memcpy_async(ctx, buf, host, FILL_BYTES, stream) == MC_OK);
    PARITY_CHECK(mc_event_record(ctx, ev_pend_stop, stream) == MC_OK);
    PARITY_SECTION("cuEventElapsedTime/pending") {
        rc = mc_event_elapsed_time(ctx, &ms2, ev_pend_start, ev_pend_stop);
    }

    PARITY_RESULT("cuEventElapsedTime/pending", "%s", parity_mc_status(rc));
    PARITY_CHECK(mc_event_synchronize(ctx, ev_pend_stop) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, ev_pend_stop) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, ev_pend_start) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, ev_unrec2) == MC_OK);
    PARITY_CHECK(mc_event_destroy(ctx, ev_unrec1) == MC_OK);

    PARITY_SECTION("cuEventDestroy/stop") {
        PARITY_CHECK(mc_event_destroy(ctx, ev_stop) == MC_OK);
    }

    PARITY_SECTION("cuEventDestroy/start") {
        PARITY_CHECK(mc_event_destroy(ctx, ev_start) == MC_OK);
    }

    PARITY_SECTION("cuEventDestroy/blocking_sync") {
        PARITY_CHECK(mc_event_destroy(ctx, ev_blocking) == MC_OK);
    }

    PARITY_SECTION("cuEventDestroy/notiming") {
        PARITY_CHECK(mc_event_destroy(ctx, ev_notiming) == MC_OK);
    }

    PARITY_SECTION("cuEventDestroy/second") {
        PARITY_CHECK(mc_event_destroy(ctx, ev_default2) == MC_OK);
    }

    PARITY_SECTION("cuEventDestroy/first") {
        rc = mc_event_destroy(ctx, ev_default);
    }

    PARITY_RESULT("cuEventDestroy/first", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuEventDestroy/null") {
        rc = mc_event_destroy(ctx, nullptr);
        PARITY_RESULT("cuEventDestroy/null", "%s", parity_mc_status(rc));
    }

    PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    PARITY_CHECK(mc_free(ctx, host) == MC_OK);
    PARITY_CHECK(mc_free(ctx, buf) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
