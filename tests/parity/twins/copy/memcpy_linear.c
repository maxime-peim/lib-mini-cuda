/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memcpy_linear.mc.c — libmc's twin of memcpy_linear.c: the same sections,
 * with the same labels, made with libmc's nearest calls.
 *
 *   cuMemcpyHtoD/DtoH/DtoD          ->  mc_memcpy(...)
 *   cuMemcpy*Async                  ->  mc_memcpy_async(..., stream)
 *   cuMemcpy (generic UVA)          ->  mc_memcpy(...)
 *   cuMemHostAlloc                  ->  mc_malloc_host(...)
 *   pageable host memory            ->  malloc + mc_host_register(...)
 *
 * libmc copies only buffers it knows (mc_malloc_* or mc_host_register), so
 * the "pageable" rows here are registered memory.  libcuda copies plain
 * pageable memory with no registration; the diff shows the registration
 * cost on libmc's side, outside the sections.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The copy sizes, smallest first; as in memcpy_linear.c. */
static const struct {
    const char *name;
    size_t bytes;
} sizes[] = {
    {"4KiB", 4096},
    {"1MiB", 1u << 20},
    {"64MiB", 64u << 20},
};

#define NSIZES (sizeof(sizes) / sizeof(sizes[0]))

/* Every buffer is as large as the largest copy. */
#define MAX_BYTES (64u << 20)

enum op {
    HTOD,
    DTOH,
    DTOD,
};

struct row {
    const char *fn;
    enum op op;
    int pinned;
    int async;
};

static const struct row rows[] = {
    {"cuMemcpyHtoD", HTOD, 0, 0},      {"cuMemcpyHtoD", HTOD, 1, 0},
    {"cuMemcpyDtoH", DTOH, 0, 0},      {"cuMemcpyDtoH", DTOH, 1, 0},
    {"cuMemcpyHtoDAsync", HTOD, 0, 1}, {"cuMemcpyHtoDAsync", HTOD, 1, 1},
    {"cuMemcpyDtoHAsync", DTOH, 0, 1}, {"cuMemcpyDtoHAsync", DTOH, 1, 1},
};

/* One copy described by a row.  mc_memcpy and mc_memcpy_async take (dst, src),
 * so the direction is applied here, as the driver calls do. */
static mc_status_t copy_row(mc_ctx_t *ctx, const struct row *r, size_t n, void *host, void *dev,
                            void *dev2, mc_stream_t *stream) {
    switch (r->op) {
    case HTOD:
        return r->async ? mc_memcpy_async(ctx, dev, host, n, stream) : mc_memcpy(ctx, dev, host, n);
    case DTOH:
        return r->async ? mc_memcpy_async(ctx, host, dev, n, stream) : mc_memcpy(ctx, host, dev, n);
    case DTOD:
        return r->async ? mc_memcpy_async(ctx, dev2, dev, n, stream) : mc_memcpy(ctx, dev2, dev, n);
    }

    return MC_EINVAL;
}

/* Fill a host buffer with a pattern, so a copy that moved the wrong bytes fails readback. */
static void fill(uint8_t *buf, size_t n, uint8_t seed) {
    for (size_t i = 0; i < n; i++) {
        buf[i] = (uint8_t)(seed + i * 131u);
    }
}

int main(void) {
    mc_status_t rc;
    mc_ctx_t *ctx;
    mc_stream_t *stream;
    void *pageable;
    void *pinned;
    void *dev_a;
    void *dev_b;
    void *readback;
    char label[96];
    const char *occurrence[] = {"first", "second"};

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    PARITY_CHECK(mc_stream_create(ctx, &stream) == MC_OK);

    pageable = malloc(MAX_BYTES);
    readback = malloc(MAX_BYTES);
    PARITY_CHECK(pageable != nullptr && readback != nullptr);
    PARITY_CHECK(mc_host_register(ctx, pageable, MAX_BYTES, 0) == MC_OK);
    PARITY_CHECK(mc_host_register(ctx, readback, MAX_BYTES, 0) == MC_OK);
    PARITY_CHECK(mc_malloc_host(ctx, MAX_BYTES, &pinned) == MC_OK);
    PARITY_CHECK(mc_malloc_device(ctx, MAX_BYTES, &dev_a) == MC_OK);
    rc = mc_malloc_device(ctx, MAX_BYTES, &dev_b);
    PARITY_CHECK(rc == MC_OK && pinned != nullptr && dev_a != nullptr && dev_b != nullptr);
    fill(pageable, MAX_BYTES, 0x11);
    fill(pinned, MAX_BYTES, 0x22);

    for (size_t o = 0; o < 2; o++) {
        for (size_t r = 0; r < sizeof(rows) / sizeof(rows[0]); r++) {
            const struct row *row = &rows[r];
            for (size_t i = 0; i < NSIZES; i++) {
                size_t n = sizes[i].bytes;
                void *host = row->pinned ? (void *)pinned : (void *)pageable;
                snprintf(label, sizeof(label), "%s/%s/%s/%s", row->fn,
                         row->pinned ? "pinned" : "pageable", sizes[i].name, occurrence[o]);
                PARITY_SECTION(label) {
                    PARITY_CHECK(copy_row(ctx, row, n, host, dev_a, dev_b, stream) == MC_OK);
                }

                PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
            }
        }
    }

    static const struct row dtod_sync = {"cuMemcpyDtoD", DTOD, 0, 0};
    static const struct row dtod_async = {"cuMemcpyDtoDAsync", DTOD, 0, 1};
    const struct row *dtod_rows[] = {&dtod_sync, &dtod_async};
    for (size_t o = 0; o < 2; o++) {
        for (size_t r = 0; r < 2; r++) {
            for (size_t i = 0; i < NSIZES; i++) {
                size_t n = sizes[i].bytes;
                snprintf(label, sizeof(label), "%s/device/%s/%s", dtod_rows[r]->fn, sizes[i].name,
                         occurrence[o]);
                PARITY_SECTION(label) {
                    PARITY_CHECK(copy_row(ctx, dtod_rows[r], n, nullptr, dev_a, dev_b, stream) ==
                                 MC_OK);
                }

                PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);
            }
        }
    }

    PARITY_SECTION("cuMemcpy/pinned-to-device/1MiB/first") {
        PARITY_CHECK(mc_memcpy(ctx, dev_a, pinned, 1u << 20) == MC_OK);
    }

    PARITY_SECTION("cuMemcpy/pinned-to-device/1MiB/second") {
        PARITY_CHECK(mc_memcpy(ctx, dev_a, pinned, 1u << 20) == MC_OK);
    }

    PARITY_SECTION("cuMemcpyAsync/pinned-to-device/1MiB/first") {
        PARITY_CHECK(mc_memcpy_async(ctx, dev_a, pinned, 1u << 20, stream) == MC_OK);
    }

    PARITY_CHECK(mc_stream_synchronize(ctx, stream) == MC_OK);

    fill(pinned, MAX_BYTES, 0x33);
    PARITY_CHECK(mc_memcpy(ctx, dev_a, pinned, MAX_BYTES) == MC_OK);
    PARITY_CHECK(mc_memcpy(ctx, readback, dev_a, MAX_BYTES) == MC_OK);
    PARITY_CHECK(memcmp(readback, pinned, MAX_BYTES) == 0);
    printf("roundtrip HtoD/DtoH verified (%u MiB)\n", MAX_BYTES >> 20);

    PARITY_CHECK(mc_host_unregister(ctx, readback) == MC_OK);
    PARITY_CHECK(mc_host_unregister(ctx, pageable) == MC_OK);
    PARITY_CHECK(mc_free(ctx, pinned) == MC_OK);
    PARITY_CHECK(mc_free(ctx, dev_a) == MC_OK);
    PARITY_CHECK(mc_free(ctx, dev_b) == MC_OK);
    PARITY_CHECK(mc_stream_destroy(ctx, stream) == MC_OK);
    free(pageable);
    free(readback);
    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
