/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * streams.c — ordering work across streams with an event.  Stream `up` copies
 * a buffer to the GPU and records an event; stream `down` waits for that event
 * on the GPU, not on the host, then copies the buffer back.  The host blocks
 * once, on `down`.
 */
#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(call)                                                                                \
    do {                                                                                           \
        mc_status_t s_ = (call);                                                                   \
        if (s_ != MC_OK) {                                                                         \
            fprintf(stderr, "%s: %s\n", #call, mc_status_name(s_));                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

enum { BYTES = 8 << 20 };

int main(void) {
    mc_ctx_t *ctx;
    CHECK(mc_init(&ctx));

    void *dev, *src, *dst;
    CHECK(mc_malloc_device(ctx, BYTES, &dev));
    CHECK(mc_malloc_host(ctx, BYTES, &src));
    CHECK(mc_malloc_host(ctx, BYTES, &dst));
    memset(src, 0x5a, BYTES);
    memset(dst, 0, BYTES);

    mc_stream_t *up, *down;
    mc_event_t *uploaded;
    CHECK(mc_stream_create(ctx, &up));
    CHECK(mc_stream_create(ctx, &down));
    CHECK(mc_event_create(ctx, &uploaded, 0));

    CHECK(mc_memcpy_async(ctx, dev, src, BYTES, up));
    CHECK(mc_event_record(ctx, uploaded, up));
    CHECK(mc_stream_wait_event(ctx, down, uploaded)); /* the GPU waits; the host does not */
    CHECK(mc_memcpy_async(ctx, dst, dev, BYTES, down));
    CHECK(mc_stream_synchronize(ctx, down));

    if (memcmp(src, dst, BYTES) != 0) {
        fprintf(stderr, "the download did not see the upload\n");
        return 1;
    }
    CHECK(mc_event_destroy(ctx, uploaded));
    CHECK(mc_stream_destroy(ctx, down));
    CHECK(mc_stream_destroy(ctx, up));
    CHECK(mc_free(ctx, dst));
    CHECK(mc_free(ctx, src));
    CHECK(mc_free(ctx, dev));
    CHECK(mc_fini(ctx));
    printf("PASS\n");
    return 0;
}
