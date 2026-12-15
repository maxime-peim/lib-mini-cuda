/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * stream_create.mc.c — libmc's twin of stream_create.c, with the same labels.
 *
 *   cuStreamCreate          ->  mc_stream_create (default flags, priority 0)
 *                               or mc_stream_create_with_priority (NON_BLOCKING)
 *   cuStreamCreateWithPriority -> mc_stream_create_with_priority
 *   cuStreamGetFlags/Priority/Id/Device/Ctx -> mc_stream_get_*
 *   cuStreamDestroy         ->  mc_stream_destroy
 *   cuStreamQuery           ->  mc_stream_query
 *
 * libmc has no capture-status query (cuStreamIsCapturing, a graph family
 * call), so that section runs empty and the diff reports it as a gap.  The
 * 2 MiB block libcuda allocates at the 9th, 25th and 41st stream has no libmc
 * counterpart: those sections differ in their calls and are gaps on the card.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>

#define NSTREAMS 40

int main(void) {
    mc_ctx_t *ctx;
    mc_ctx_t *got_ctx = nullptr;
    mc_stream_t *streams[NSTREAMS];
    mc_stream_t *nonblocking;
    mc_stream_t *prio_high;
    mc_stream_t *prio_low;
    unsigned int flags = 0;
    int priority = 0;
    int got_dev = -1;
    uint64_t id = 0;
    char label[64];
    mc_status_t rc = MC_OK;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    for (int i = 0; i < NSTREAMS; i++) {
        snprintf(label, sizeof(label), "cuStreamCreate/default/%02d", i + 1);
        PARITY_SECTION(label) {
            PARITY_CHECK(mc_stream_create(ctx, &streams[i]) == MC_OK);
        }
    }

    PARITY_RESULT("cuStreamCreate/default/01", "%s", streams[0] != nullptr ? "created" : "null");
    printf("streams created: 1st %p 9th %p 17th %p\n", (void *)streams[0], (void *)streams[8],
           (void *)streams[16]);

    PARITY_SECTION("cuStreamCreate/nonblocking/first") {
        PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 0, &nonblocking) ==
                     MC_OK);
    }

    PARITY_RESULT("cuStreamCreate/nonblocking/first", "%s",
                  nonblocking != nullptr ? "created" : "null");

    PARITY_SECTION("cuStreamCreateWithPriority/greatest") {
        PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING,
                                                    MC_STREAM_PRIORITY_GREATEST,
                                                    &prio_high) == MC_OK);
    }

    PARITY_CHECK(mc_stream_get_priority(ctx, prio_high, &priority) == MC_OK);
    PARITY_RESULT("cuStreamCreateWithPriority/greatest", "priority %d", priority);

    PARITY_SECTION("cuStreamCreateWithPriority/least") {
        PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING,
                                                    MC_STREAM_PRIORITY_LEAST, &prio_low) == MC_OK);
    }

    PARITY_CHECK(mc_stream_get_priority(ctx, prio_low, &priority) == MC_OK);
    PARITY_RESULT("cuStreamCreateWithPriority/least", "priority %d", priority);

    PARITY_SECTION("cuStreamGetFlags/nonblocking") {
        PARITY_CHECK(mc_stream_get_flags(ctx, nonblocking, &flags) == MC_OK);
    }

    PARITY_RESULT("cuStreamGetFlags/nonblocking", "0x%x", flags);

    PARITY_SECTION("cuStreamGetPriority/greatest") {
        PARITY_CHECK(mc_stream_get_priority(ctx, prio_high, &priority) == MC_OK);
    }

    PARITY_RESULT("cuStreamGetPriority/greatest", "%d", priority);

    PARITY_SECTION("cuStreamGetId/first") {
        PARITY_CHECK(mc_stream_get_id(ctx, streams[0], &id) == MC_OK);
    }

    PARITY_RESULT("cuStreamGetId/first", "%llu", (unsigned long long)id);

    PARITY_SECTION("cuStreamGetDevice/first") {
        PARITY_CHECK(mc_stream_get_device(ctx, streams[0], &got_dev) == MC_OK);
    }

    PARITY_RESULT("cuStreamGetDevice/first", "device %d", got_dev);

    PARITY_SECTION("cuStreamGetCtx/first") {
        PARITY_CHECK(mc_stream_get_ctx(ctx, streams[0], &got_ctx) == MC_OK);
    }

    PARITY_RESULT("cuStreamGetCtx/first", "%s", got_ctx == ctx ? "creating context" : "other");

    /* No capture-status query in libmc (a graph family call). */
    PARITY_SECTION("cuStreamIsCapturing/first") {
        /* no capture status query in libmc */
    }

    PARITY_SECTION("cuStreamQuery/idle") {
        rc = mc_stream_query(ctx, streams[0]);
    }

    PARITY_RESULT("cuStreamQuery/idle", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuStreamDestroy/prio_low") {
        rc = mc_stream_destroy(ctx, prio_low);
    }

    PARITY_RESULT("cuStreamDestroy/prio_low", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuStreamDestroy/prio_high") {
        PARITY_CHECK(mc_stream_destroy(ctx, prio_high) == MC_OK);
    }

    PARITY_SECTION("cuStreamDestroy/nonblocking") {
        rc = mc_stream_destroy(ctx, nonblocking);
    }

    PARITY_RESULT("cuStreamDestroy/nonblocking", "%s", parity_mc_status(rc));

    for (int i = NSTREAMS - 1; i >= 0; i--) {
        snprintf(label, sizeof(label), "cuStreamDestroy/default/%02d", i + 1);
        PARITY_SECTION(label) {
            PARITY_CHECK(mc_stream_destroy(ctx, streams[i]) == MC_OK);
        }
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
