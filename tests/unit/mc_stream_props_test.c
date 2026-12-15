/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_stream_props_test — the host-side rules of stream flags, priority, id and
 * attribute slots (stream/props.c), with the values libcuda-research measured
 * on the NVIDIA A2, 615.71.09: priority clamped to [-5, 0] (cards/stream/
 * cuStreamCreate.md, priority_clamp), flags 0x1 the only one valid (create
 * with 0x3 and 0x8 refused), cooperative and unknown attribute IDs refused
 * (cuStreamAttributes.md).  No GPU: nothing is opened.
 */

#include "stream/props.h"

#include <mc/mc_stream.h>

#include <stdint.h>
#include <stdio.h>

static int failures;

#define EXPECT(cond, ...)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int main(void) {
    uint64_t first;
    uint64_t second;

    /* The constants the parity twins and the cards quote. */
    EXPECT(MC_STREAM_NON_BLOCKING == 0x1u, "NON_BLOCKING is 0x1");
    EXPECT(MC_STREAM_PRIORITY_GREATEST == -5, "greatest priority is -5");
    EXPECT(MC_STREAM_PRIORITY_LEAST == 0, "least priority is 0");
    EXPECT(MC_STREAM_ATTR_SLOTS == 4, "four attribute slots");

    /* Flags: 0 and NON_BLOCKING only. */
    EXPECT(mc__stream_flags_valid(0u), "flags 0 is valid");
    EXPECT(mc__stream_flags_valid(0x1u), "flags 0x1 is valid");
    EXPECT(!mc__stream_flags_valid(0x2u), "flags 0x2 is refused");
    EXPECT(!mc__stream_flags_valid(0x3u), "flags 0x3 is refused");
    EXPECT(!mc__stream_flags_valid(0x8u), "flags 0x8 is refused");

    /* Priority: clamped to [-5, 0], as cuStreamCreateWithPriority. */
    EXPECT(mc__stream_clamp_priority(1) == 0, "priority 1 clamps to 0");
    EXPECT(mc__stream_clamp_priority(100) == 0, "priority 100 clamps to 0");
    EXPECT(mc__stream_clamp_priority(0) == 0, "priority 0 stays");
    EXPECT(mc__stream_clamp_priority(-3) == -3, "priority -3 stays");
    EXPECT(mc__stream_clamp_priority(-5) == -5, "priority -5 stays");
    EXPECT(mc__stream_clamp_priority(-10) == -5, "priority -10 clamps to -5");

    /* Ids: strictly increasing within the process. */
    first = mc__stream_next_id();
    second = mc__stream_next_id();
    EXPECT(second == first + 1, "ids are consecutive: %llu then %llu", (unsigned long long)first,
           (unsigned long long)second);
    EXPECT(first >= 1, "ids start at 1");

    /* Attribute slots: the four attributes libmc holds, the rest refused. */
    EXPECT(mc__stream_attr_slot(MC_STREAM_ATTR_ACCESS_POLICY_WINDOW) == 0, "access policy slot 0");
    EXPECT(mc__stream_attr_slot(MC_STREAM_ATTR_SYNC_POLICY) == 1, "sync policy slot 1");
    EXPECT(mc__stream_attr_slot(MC_STREAM_ATTR_PRIORITY) == 2, "priority slot 2");
    EXPECT(mc__stream_attr_slot(MC_STREAM_ATTR_MEM_SYNC_DOMAIN) == 3, "memory domain slot 3");
    EXPECT(mc__stream_attr_slot((mc_stream_attr_t)2) == -1, "cooperative (launch-only) refused");
    EXPECT(mc__stream_attr_slot((mc_stream_attr_t)999) == -1, "unknown attribute refused");

    if (failures != 0) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    printf("mc_stream_props_test: ok\n");
    return 0;
}
