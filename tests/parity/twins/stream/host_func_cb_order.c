/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * host_func_cb_order.c — libmc's twin of libcuda-research probes/stream/host_func_cb_order.c, with
 * the same labels.  The long memset is a 512 MiB mc_memcpy_async from a host buffer (libmc has no
 * memset); the one-word memsets are mc_stream_write_value32 on the DEVICEMAP-style host buffer.
 */

#define _GNU_SOURCE

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

#define BIG_BYTES (512u * 1024u * 1024u)

static volatile unsigned int *sentinel;
static volatile unsigned int cb_entry;
static volatile unsigned int cb_exit;
static volatile int cb_started;
static volatile int cb_done;

static void sleep_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};

    nanosleep(&ts, nullptr);
}

static void stream_cb(mc_stream_t *st, mc_status_t status, void *data) {
    (void)st;
    (void)status;
    (void)data;
    cb_started = 1;
    cb_entry = *sentinel;
    sleep_ms(100);
    cb_exit = *sentinel;
    cb_done = 1;
}

static void label(char *buf, size_t cap, const char *base, int n) {
    if (n == 1) {
        snprintf(buf, cap, "%s", base);
    } else {
        snprintf(buf, cap, "%s/%d", base, n);
    }
}

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *s;
    void *big;
    void *big_host;
    void *hp;
    char lbl[128];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &s) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, 4096, &hp) == MC_OK);
    sentinel = (volatile unsigned int *)hp;
    PARITY_CHECK(mc_malloc_device(ctx, BIG_BYTES, &big) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, BIG_BYTES, &big_host) == MC_OK);

    for (int n = 1; n <= 3; n++) {
        unsigned int sent_v = 0x100u * (unsigned)n + 2u;
        unsigned int after_v = 0x100u * (unsigned)n + 3u;

        *sentinel = 0;
        cb_started = 0;
        cb_done = 0;
        label(lbl, sizeof(lbl), "cuMemsetD32Async/cb_long", n);
        PARITY_SECTION(lbl) {
            PARITY_CHECK(mc_memcpy_async(ctx, big, big_host, BIG_BYTES, s) == MC_OK);
        }

        label(lbl, sizeof(lbl), "cuMemsetD32Async/cb_sentinel", n);
        PARITY_SECTION(lbl) {
            PARITY_CHECK(mc_stream_write_value32(ctx, s, hp, sent_v, 0) == MC_OK);
        }

        label(lbl, sizeof(lbl), "cuStreamAddCallback/order", n);
        PARITY_SECTION(lbl) {
            PARITY_CHECK(mc_stream_add_callback(ctx, s, stream_cb, nullptr, 0) == MC_OK);
        }

        label(lbl, sizeof(lbl), "cuMemsetD32Async/cb_after", n);
        PARITY_SECTION(lbl) {
            PARITY_CHECK(mc_stream_write_value32(ctx, s, hp, after_v, 0) == MC_OK);
        }

        label(lbl, sizeof(lbl), "cuStreamSynchronize/cb_order", n);
        PARITY_SECTION(lbl) {
            PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
        }

        PARITY_CHECK(cb_done == 1);
        label(lbl, sizeof(lbl), "cb_order/entry_after_earlier_work", n);
        PARITY_RESULT(lbl, "%d", cb_entry == sent_v);
        label(lbl, sizeof(lbl), "cb_order/exit_before_later_work", n);
        PARITY_RESULT(lbl, "%d", cb_exit == sent_v);
        label(lbl, sizeof(lbl), "cb_order/later_work_after_sync", n);
        PARITY_RESULT(lbl, "%d", *sentinel == after_v);
    }

    PARITY_CHECK(mc_stream_destroy(ctx, s) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big) == MC_OK);
    PARITY_CHECK(mc_free(ctx, big_host) == MC_OK);
    PARITY_CHECK(mc_free(ctx, hp) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
