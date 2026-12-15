/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * priority_clamp.c — libmc's twin of the research probe of the same name, with
 * the same labels.  The NULL-output cases run here too: libmc refuses a NULL
 * output in the same process, and the export holds their results.  The
 * destroyed-handle cases are not run: libcuda crashes on them (SIGSEGV, one per
 * process in research), and a freed handle is a caller error in libmc
 * (mc_stream.h).  They print `not run`, which the cuStreamGetProperties card holds
 * as intended.
 *
 *   cuStreamCreateWithPriority -> mc_stream_create_with_priority
 *   cuStreamCreate             -> mc_stream_create_with_priority (flags, priority 0)
 *   cuStreamGetFlags/Priority/Id/Device/Ctx -> mc_stream_get_*
 *   cuStreamDestroy            -> mc_stream_destroy
 *
 * The special streams are passed as their handles: MC_STREAM_LEGACY (the NULL
 * stream, as libcuda's legacy stream is) and MC_STREAM_PER_THREAD.  The NULL
 * stream is libmc's default stream.  Ids are libmc's own counter, not libcuda's
 * (the id sections differ).
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <string.h>

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *made;
    mc_status_t rc;
    mc_ctx_t *got_ctx = nullptr;
    unsigned int flags = 99;
    int prio = 99;
    uint64_t id = 0;
    int got_dev = 99;
    char label[80];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    /* Priority clamping at creation, read back with mc_stream_get_priority. */
    PARITY_SECTION("cuStreamCreateWithPriority/clamp_above_least") {
        PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 1, &made) ==
                     MC_OK);
    }

    PARITY_CHECK(mc_stream_get_priority(ctx, made, &prio) == MC_OK);
    PARITY_RESULT("cuStreamGetPriority/clamp_above_least", "%d", prio);
    PARITY_CHECK(mc_stream_destroy(ctx, made) == MC_OK);

    PARITY_SECTION("cuStreamCreateWithPriority/clamp_below_greatest") {
        PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, -10, &made) ==
                     MC_OK);
    }

    PARITY_CHECK(mc_stream_get_priority(ctx, made, &prio) == MC_OK);
    PARITY_RESULT("cuStreamGetPriority/clamp_below_greatest", "%d", prio);
    PARITY_CHECK(mc_stream_destroy(ctx, made) == MC_OK);

    PARITY_SECTION("cuStreamCreateWithPriority/clamp_far_above") {
        PARITY_CHECK(mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, 100, &made) ==
                     MC_OK);
    }

    PARITY_CHECK(mc_stream_get_priority(ctx, made, &prio) == MC_OK);
    PARITY_RESULT("cuStreamGetPriority/clamp_far_above", "%d", prio);
    PARITY_CHECK(mc_stream_destroy(ctx, made) == MC_OK);

    PARITY_SECTION("cuStreamCreateWithPriority/default_blocking") {
        PARITY_CHECK(mc_stream_create_with_priority(ctx, 0, 0, &made) == MC_OK);
    }

    PARITY_CHECK(mc_stream_get_flags(ctx, made, &flags) == MC_OK);
    PARITY_CHECK(mc_stream_get_priority(ctx, made, &prio) == MC_OK);
    PARITY_RESULT("cuStreamCreateWithPriority/default_blocking", "flags 0x%x priority %d", flags,
                  prio);
    PARITY_CHECK(mc_stream_destroy(ctx, made) == MC_OK);

    /* Flag words the create call refuses: only bit 0 is defined. */
    PARITY_SECTION("cuStreamCreate/flags_0x8") {
        rc = mc_stream_create_with_priority(ctx, 0x8u, 0, &made);
    }

    PARITY_RESULT("cuStreamCreate/flags_0x8", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        PARITY_CHECK(mc_stream_destroy(ctx, made) == MC_OK);
    }

    PARITY_SECTION("cuStreamCreate/flags_0x3") {
        rc = mc_stream_create_with_priority(ctx, 0x3u, 0, &made);
    }

    PARITY_RESULT("cuStreamCreate/flags_0x3", "%s", parity_mc_status(rc));
    if (rc == MC_OK) {
        PARITY_CHECK(mc_stream_destroy(ctx, made) == MC_OK);
    }

    /* The special streams, as their handles, and the NULL stream. */
    static mc_stream_t *const cases_s[] = {MC_STREAM_LEGACY, MC_STREAM_PER_THREAD, nullptr};
    static const char *cases[] = {"legacy", "per_thread", "null"};
    for (int i = 0; i < 3; i++) {
        mc_stream_t *s = cases_s[i];

        snprintf(label, sizeof(label), "cuStreamGetFlags/%s", cases[i]);
        PARITY_SECTION(label) {
            flags = 99;
            rc = mc_stream_get_flags(ctx, s, &flags);
            PARITY_RESULT(label, "%s flags 0x%x", parity_mc_status(rc), flags);
        }

        snprintf(label, sizeof(label), "cuStreamGetPriority/%s", cases[i]);
        PARITY_SECTION(label) {
            prio = 99;
            rc = mc_stream_get_priority(ctx, s, &prio);
            PARITY_RESULT(label, "%s priority %d", parity_mc_status(rc), prio);
        }

        snprintf(label, sizeof(label), "cuStreamGetId/%s", cases[i]);
        PARITY_SECTION(label) {
            id = 0;
            rc = mc_stream_get_id(ctx, s, &id);
            PARITY_RESULT(label, "%s id %llu", parity_mc_status(rc), (unsigned long long)id);
        }

        snprintf(label, sizeof(label), "cuStreamGetDevice/%s", cases[i]);
        PARITY_SECTION(label) {
            got_dev = 99;
            rc = mc_stream_get_device(ctx, s, &got_dev);
            PARITY_RESULT(label, "%s device %d", parity_mc_status(rc), got_dev);
        }

        snprintf(label, sizeof(label), "cuStreamGetCtx/%s", cases[i]);
        PARITY_SECTION(label) {
            got_ctx = nullptr;
            rc = mc_stream_get_ctx(ctx, s, &got_ctx);
            PARITY_RESULT(label, "%s ctx %s", parity_mc_status(rc),
                          got_ctx == ctx ? "current" : "other");
        }
    }

    /* NULL output pointers, and the destroyed handles that crash libcuda. */
    /* The A2's greatest priority (libcuda's cuCtxGetStreamPriorityRange; not in libmc yet). */
    PARITY_SECTION("cuStreamCreateWithPriority/null_out") {
        rc = mc_stream_create_with_priority(ctx, MC_STREAM_NON_BLOCKING, -5, nullptr);
    }

    PARITY_RESULT("cuStreamCreateWithPriority/null_out", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetFlags/null_out") {
        rc = mc_stream_get_flags(ctx, nullptr, nullptr);
    }

    PARITY_RESULT("cuStreamGetFlags/null_out", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetPriority/null_out") {
        rc = mc_stream_get_priority(ctx, nullptr, nullptr);
    }

    PARITY_RESULT("cuStreamGetPriority/null_out", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetId/null_out") {
        rc = mc_stream_get_id(ctx, nullptr, nullptr);
    }

    PARITY_RESULT("cuStreamGetId/null_out", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetDevice/null_out") {
        rc = mc_stream_get_device(ctx, nullptr, nullptr);
    }

    PARITY_RESULT("cuStreamGetDevice/null_out", "%s", parity_mc_status(rc));
    PARITY_SECTION("cuStreamGetCtx/null_out") {
        rc = mc_stream_get_ctx(ctx, nullptr, nullptr);
    }

    PARITY_RESULT("cuStreamGetCtx/null_out", "%s", parity_mc_status(rc));
    PARITY_RESULT("cuStreamGetFlags/destroyed", "not run");
    PARITY_RESULT("cuStreamGetPriority/destroyed", "not run");
    PARITY_RESULT("cuStreamGetId/destroyed", "not run");
    PARITY_RESULT("cuStreamGetCtx/destroyed", "not run");

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
