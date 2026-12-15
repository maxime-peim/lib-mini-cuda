/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_pool_pick_test — channel/pool.c's pick replays libcuda-research's
 * stream/pool_pick (NVIDIA A2, 615.71.09, gVisor, research bf87868b) and
 * must give each stream the channel libcuda gave it.  The expected indices
 * are the doorbell tokens of that capture: graphics channel k rang 0x2 + k,
 * channel k of copy TSG B 0x10005 + k.
 * No GPU: the pool is its pick state and a channel array, nothing opened.
 */

#include "channel/channel.h"
#include "channel/pool.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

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

#define COPY_TSGS 2

/* A probe stream: the channel it took at its first graphics work and at its
 * first host-to-device copy, as mc__stream_gr and mc__stream_copy keep them. */
struct stream {
    mc_channel_t *gr;
    mc_channel_t *to_dev;
};

static mc_pool_t pool;

static int gr_index(const mc_channel_t *ch) {
    return (int)(ch - mc__pool_gr(&pool, 0));
}

static int copy_index(const mc_channel_t *ch) {
    return (int)(ch - mc__pool_copy(&pool, 0, 0));
}

/* The stream's graphics work (pool_pick's 4 KiB memset), on the channel it
 * holds or the one the pick gives it; checks that channel is `want`. */
static void use(const char *label, struct stream *s, int want) {
    if (s->gr == nullptr) {
        s->gr = mc__pool_pick_gr(&pool);
    }

    mc__pool_used(&pool, s->gr);
    EXPECT(gr_index(s->gr) == want, "%s: graphics channel %d, libcuda's %d", label, gr_index(s->gr),
           want);
}

/* The stream's 64 KiB pinned host-to-device copy, on copy TSG B. */
static void copy(const char *label, struct stream *s, int want) {
    if (s->to_dev == nullptr) {
        s->to_dev = mc__pool_pick_copy(&pool, mc__pool_copy_tsg(&pool, true));
    }

    mc__pool_used(&pool, s->to_dev);
    EXPECT(copy_index(s->to_dev) == want, "%s: copy channel %d, libcuda's %d", label,
           copy_index(s->to_dev), want);
}

int main(void) {
    static const int retouch[8] = {4, 1, 6, 0, 7, 2, 5, 3};
    static const int copy_retouch[4] = {2, 0, 3, 1};
    /* The tokens, minus 0x2 (graphics) or 0x10005 (copy TSG B). */
    static const int first[8] = {1, 2, 3, 4, 5, 6, 7, 0};
    static const int after[8] = {5, 2, 7, 0, 1, 6, 3, 4};
    static const int copy_first[4] = {1, 2, 3, 0};
    static const int copy_after[4] = {3, 1, 0, 2};
    struct stream null_stream = {};
    struct stream s[8] = {};
    struct stream t[8] = {};
    struct stream u = {};
    struct stream v = {};
    struct stream w = {};
    struct stream c[4] = {};
    struct stream d[4] = {};
    char label[64];

    pool.count = MC_POOL_GR_CHANNELS + COPY_TSGS * MC_POOL_COPY_CHANNELS;
    pool.ch = calloc((size_t)pool.count, sizeof(*pool.ch));
    if (pool.ch == nullptr || mc__pool_pick_init(&pool, COPY_TSGS) != 0) {
        printf("FAIL: out of memory\n");
        return 1;
    }

    /* The null stream is fixed on channel 0 of each, as mc__streams_init. */
    null_stream.gr = mc__pool_gr(&pool, 0);
    null_stream.to_dev = mc__pool_copy(&pool, 0, 0);

    for (int i = 0; i < 8; i++) {
        snprintf(label, sizeof(label), "pick/first/s%d", i);
        use(label, &s[i], first[i]);
    }

    for (int k = 0; k < 8; k++) {
        snprintf(label, sizeof(label), "pick/retouch/s%d", retouch[k]);
        use(label, &s[retouch[k]], first[retouch[k]]);
    }

    for (int i = 0; i < 8; i++) {
        snprintf(label, sizeof(label), "pick/after/t%d", i);
        use(label, &t[i], after[i]);
    }

    for (int i = 0; i < 8; i++) {
        snprintf(label, sizeof(label), "pick/busy-retouch/t%d", i);
        use(label, &t[i], after[i]);
    }

    /* A busy channel is not skipped as such. */
    use("pick/busy/queued-t0", &t[0], 5);
    use("pick/busy/new-u", &u, 2);
    use("pick/null/use", &null_stream, 0);
    use("pick/null/new-v", &v, 7);
    /* Destroying s0..s7 changes nothing: the pool forgets no channel. */
    use("pick/destroy/new-w", &w, 6);

    for (int i = 0; i < 4; i++) {
        snprintf(label, sizeof(label), "pick/copy-first/c%d", i);
        copy(label, &c[i], copy_first[i]);
    }

    for (int k = 0; k < 4; k++) {
        snprintf(label, sizeof(label), "pick/copy-retouch/c%d", copy_retouch[k]);
        copy(label, &c[copy_retouch[k]], copy_first[copy_retouch[k]]);
    }

    for (int i = 0; i < 4; i++) {
        snprintf(label, sizeof(label), "pick/copy-after/d%d", i);
        copy(label, &d[i], copy_after[i]);
    }

    /* The copies moved no graphics channel's recency or runqueue: w's use on
     * channel 6 leaves the odd runqueue next, whose oldest channel is 1. */
    EXPECT(gr_index(mc__pool_pick_gr(&pool)) == 1, "graphics pick after the copies: %d, want 1",
           gr_index(mc__pool_pick_gr(&pool)));

    /* The first copy TSG takes host-to-device copies, the last device-to-host
     * (pool_map, on the A2's two). */
    EXPECT(mc__pool_copy_tsg(&pool, true) == 0, "to-device copy TSG");
    EXPECT(mc__pool_copy_tsg(&pool, false) == COPY_TSGS - 1, "from-device copy TSG");

    /* A channel outside the pool, or no pool, counts nothing. */
    mc_channel_t outside = {};
    uint64_t tick = pool.tick;

    mc__pool_used(&pool, &outside);
    mc__pool_used(nullptr, mc__pool_gr(&pool, 1));
    EXPECT(pool.tick == tick, "a channel outside the pool moved the tick");

    free(pool.used);
    free(pool.ch);
    if (failures != 0) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    printf("ok\n");
    return 0;
}
