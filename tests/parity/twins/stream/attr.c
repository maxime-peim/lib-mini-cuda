/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * attr.mc.c — libmc's twin of attr.c, with the same labels.
 *
 *   cuStreamSetAttribute    ->  mc_stream_set_attribute
 *   cuStreamGetAttribute    ->  mc_stream_get_attribute
 *   cuStreamCopyAttributes  ->  mc_stream_copy_attributes
 *
 * The green-context and device-resource queries are the cuStreamGreenCtx
 * family's: libmc has no green contexts, so those two sections run empty.
 * The NULL-argument cases are not here (attr_null.c; libcuda crashes on them).
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <string.h>

#define BYTES 4096

int main(void) {
    mc_ctx_t *ctx;
    mc_stream_t *src;
    mc_stream_t *dst;
    mc_stream_t *fresh;
    void *buf;
    mc_stream_attr_value_t value;
    mc_stream_attr_value_t got;
    mc_status_t rc;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &src) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &dst) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, BYTES, &buf) == MC_OK);

    /* Priority 1 is above the least (0), so it is clamped to 0. */
    memset(&value, 0, sizeof(value));
    value.priority = 1;
    PARITY_SECTION("cuStreamSetAttribute/priority") {
        PARITY_CHECK(mc_stream_set_attribute(ctx, src, MC_STREAM_ATTR_PRIORITY, &value) == MC_OK);
    }

    memset(&got, 0, sizeof(got));
    PARITY_SECTION("cuStreamGetAttribute/priority") {
        PARITY_CHECK(mc_stream_get_attribute(ctx, src, MC_STREAM_ATTR_PRIORITY, &got) == MC_OK);
    }

    PARITY_RESULT("cuStreamGetAttribute/priority", "%d", got.priority);

    PARITY_SECTION("cuStreamCopyAttributes/priority") {
        PARITY_CHECK(mc_stream_copy_attributes(ctx, dst, src) == MC_OK);
    }

    memset(&value, 0, sizeof(value));
    value.access_policy_window.base = buf;
    value.access_policy_window.num_bytes = BYTES;
    value.access_policy_window.hit_ratio = 0.5f;
    value.access_policy_window.hit_prop = MC_ACCESS_PROPERTY_PERSISTING;
    value.access_policy_window.miss_prop = MC_ACCESS_PROPERTY_STREAMING;
    PARITY_SECTION("cuStreamSetAttribute/access_policy") {
        rc = mc_stream_set_attribute(ctx, src, MC_STREAM_ATTR_ACCESS_POLICY_WINDOW, &value);
    }

    PARITY_RESULT("cuStreamSetAttribute/access_policy", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuStreamGetGreenCtx/default") {
        /* no green contexts in libmc */
    }

    PARITY_SECTION("cuStreamGetDevResource/sm") {
        /* no device resources in libmc */
    }

    /* Greatest priority, then least, read back. */
    memset(&value, 0, sizeof(value));
    value.priority = -5;
    PARITY_SECTION("cuStreamSetAttribute/priority_greatest") {
        rc = mc_stream_set_attribute(ctx, src, MC_STREAM_ATTR_PRIORITY, &value);
    }

    PARITY_RESULT("cuStreamSetAttribute/priority_greatest", "%s", parity_mc_status(rc));
    memset(&got, 0, sizeof(got));
    PARITY_SECTION("cuStreamGetAttribute/priority_after_greatest") {
        rc = mc_stream_get_attribute(ctx, src, MC_STREAM_ATTR_PRIORITY, &got);
    }

    PARITY_RESULT("cuStreamGetAttribute/priority_after_greatest", "%s value %d",
                  parity_mc_status(rc), got.priority);

    memset(&value, 0, sizeof(value));
    value.priority = 0;
    PARITY_SECTION("cuStreamSetAttribute/priority_least") {
        rc = mc_stream_set_attribute(ctx, dst, MC_STREAM_ATTR_PRIORITY, &value);
    }

    memset(&got, 0, sizeof(got));
    PARITY_SECTION("cuStreamGetAttribute/priority_after_least") {
        rc = mc_stream_get_attribute(ctx, dst, MC_STREAM_ATTR_PRIORITY, &got);
    }

    PARITY_RESULT("cuStreamGetAttribute/priority_after_least", "%s value %d", parity_mc_status(rc),
                  got.priority);

    /* Copy carries the greatest priority set on src to a fresh stream. */
    PARITY_CHECK(mc_stream_create(ctx, &fresh) == MC_OK);
    PARITY_SECTION("cuStreamCopyAttributes/priority_from_greatest") {
        rc = mc_stream_copy_attributes(ctx, fresh, src);
    }

    PARITY_RESULT("cuStreamCopyAttributes/priority_from_greatest", "%s", parity_mc_status(rc));
    memset(&got, 0, sizeof(got));
    PARITY_SECTION("cuStreamGetAttribute/priority_on_copy") {
        rc = mc_stream_get_attribute(ctx, fresh, MC_STREAM_ATTR_PRIORITY, &got);
    }

    PARITY_RESULT("cuStreamGetAttribute/priority_on_copy", "%s value %d", parity_mc_status(rc),
                  got.priority);

    memset(&got, 0, sizeof(got));
    PARITY_SECTION("cuStreamGetAttribute/access_policy_readback") {
        rc = mc_stream_get_attribute(ctx, src, MC_STREAM_ATTR_ACCESS_POLICY_WINDOW, &got);
    }

    PARITY_RESULT("cuStreamGetAttribute/access_policy_readback",
                  "%s bytes %zu hit %.2f hitProp %d missProp %d", parity_mc_status(rc),
                  got.access_policy_window.num_bytes, got.access_policy_window.hit_ratio,
                  (int)got.access_policy_window.hit_prop, (int)got.access_policy_window.miss_prop);

    memset(&value, 0, sizeof(value));
    value.sync_policy = 3; /* CU_SYNC_POLICY_YIELD */
    PARITY_SECTION("cuStreamSetAttribute/sync_policy_yield") {
        rc = mc_stream_set_attribute(ctx, src, MC_STREAM_ATTR_SYNC_POLICY, &value);
    }

    PARITY_RESULT("cuStreamSetAttribute/sync_policy_yield", "%s", parity_mc_status(rc));
    memset(&got, 0, sizeof(got));
    PARITY_SECTION("cuStreamGetAttribute/sync_policy_after_yield") {
        rc = mc_stream_get_attribute(ctx, src, MC_STREAM_ATTR_SYNC_POLICY, &got);
    }

    PARITY_RESULT("cuStreamGetAttribute/sync_policy_after_yield", "%s value %d",
                  parity_mc_status(rc), got.sync_policy);

    memset(&value, 0, sizeof(value));
    value.mem_sync_domain = 1; /* CU_LAUNCH_MEM_SYNC_DOMAIN_REMOTE */
    PARITY_SECTION("cuStreamSetAttribute/mem_sync_domain_remote") {
        rc = mc_stream_set_attribute(ctx, src, MC_STREAM_ATTR_MEM_SYNC_DOMAIN, &value);
    }

    PARITY_RESULT("cuStreamSetAttribute/mem_sync_domain_remote", "%s", parity_mc_status(rc));
    memset(&got, 0, sizeof(got));
    PARITY_SECTION("cuStreamGetAttribute/mem_sync_domain_after_remote") {
        rc = mc_stream_get_attribute(ctx, src, MC_STREAM_ATTR_MEM_SYNC_DOMAIN, &got);
    }

    PARITY_RESULT("cuStreamGetAttribute/mem_sync_domain_after_remote", "%s value %d",
                  parity_mc_status(rc), got.mem_sync_domain);

    memset(&value, 0, sizeof(value));
    value.mem_sync_domain = 0; /* CU_LAUNCH_MEM_SYNC_DOMAIN_DEFAULT */
    PARITY_SECTION("cuStreamSetAttribute/mem_sync_domain_default") {
        rc = mc_stream_set_attribute(ctx, src, MC_STREAM_ATTR_MEM_SYNC_DOMAIN, &value);
    }

    PARITY_RESULT("cuStreamSetAttribute/mem_sync_domain_default", "%s", parity_mc_status(rc));

    /* Refusals: a launch-only attribute (CU_LAUNCH_ATTRIBUTE_COOPERATIVE = 2), and an unknown ID.
     */
    memset(&value, 0, sizeof(value));
    value.priority = 0;
    PARITY_SECTION("cuStreamSetAttribute/cooperative") {
        rc = mc_stream_set_attribute(ctx, src, (mc_stream_attr_t)2, &value);
    }

    PARITY_RESULT("cuStreamSetAttribute/cooperative", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuStreamSetAttribute/unknown_id") {
        rc = mc_stream_set_attribute(ctx, src, (mc_stream_attr_t)999, &value);
    }

    PARITY_RESULT("cuStreamSetAttribute/unknown_id", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuStreamGetAttribute/cooperative") {
        rc = mc_stream_get_attribute(ctx, src, (mc_stream_attr_t)2, &got);
    }

    PARITY_RESULT("cuStreamGetAttribute/cooperative", "%s", parity_mc_status(rc));

    PARITY_CHECK(mc_stream_destroy(ctx, fresh) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, dst) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, src) == MC_OK);
    PARITY_CHECK(mc_free(ctx, buf) == MC_OK);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
