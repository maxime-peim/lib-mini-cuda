/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_allocation_test.c — allocation-API edge cases:
 *   1. mc_malloc_host_wc round-trips — a WC buffer seeds an H2D, the
 *      data comes back through a cached buffer intact.
 *   2. mc_malloc_managed round-trips — the CPU writes managed memory, a copy
 *      reads it on the GPU (UVM services the copy engine's fault) and another
 *      writes it back into managed memory the CPU then reads.
 *   3. An mc_free_async of a plain device allocation, on a stream destroyed
 *      before the free retires: a later synchronize releases it without
 *      reading the gone stream's channels (it crashed there once).
 *   4. Device-to-device copies at every alignment of the copy kernels
 *      (16, 4 and 1 bytes) and lengths with a tail: the bytes arrive and the
 *      ones around the destination are untouched.
 *   5. Host-to-device copies either side of the inline limit (24576 bytes:
 *      inline on the graphics channel up to it, a copy engine above), odd
 *      lengths and destinations included, the bytes around untouched.
 *   6. A copy between two pinned buffers, which the CPU makes, waits for the
 *      stream's earlier work: it reads what a device-to-host copy queued
 *      before it wrote.
 */
#include "mc_test_helpers.h"

#include <mc/mc.h>

#include <emmintrin.h> /* _mm_clflush */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* WC opt-in round trip: seed a write-combined host buffer (CPU writes —
 * the direction WC is for), H2D into a device buffer, D2H back into a
 * CACHED host buffer, verify there.  Verifying in the cached buffer keeps
 * the test fast (reading a WC buffer runs at ~30 MB/s) and exercises
 * both allocator variants side by side. */
static int test_wc_roundtrip(mc_ctx_t *ctx) {
    enum {
        N = 1u << 20
    }; /* 1 MiB */

    uint32_t *wc = nullptr;
    uint32_t *dev = nullptr;
    uint32_t *rd = nullptr;

    (void)mc_malloc_host_wc(ctx, N, (void **)&wc);
    (void)mc_malloc_device(ctx, N, (void **)&dev);
    (void)mc_malloc_host(ctx, N, (void **)&rd);
    size_t nw = N / 4;
    size_t i;
    size_t bad;
    int rc = 0;

    if (wc == nullptr || dev == nullptr || rd == nullptr) {
        fprintf(stderr, "test_wc_roundtrip: alloc failed (wc=%p dev=%p rd=%p)\n", (void *)wc,
                (void *)dev, (void *)rd);
        rc = -1;
        goto cleanup;
    }

    for (i = 0; i < nw; i++) {
        wc[i] = 0xA5000000u | (uint32_t)i;
    }

    for (i = 0; i < nw; i++) {
        rd[i] = 0xDEADBEEFu;
    }

    if (mc_memcpy(ctx, dev, wc, N) != MC_OK || mc_memcpy(ctx, rd, dev, N) != MC_OK) {
        fprintf(stderr, "test_wc_roundtrip: mc_memcpy failed\n");
        rc = -1;
        goto cleanup;
    }

    for (bad = 0; bad < nw; bad++) {
        if (rd[bad] != (0xA5000000u | (uint32_t)bad)) {
            fprintf(stderr, "test_wc_roundtrip: verify FAIL at dword %zu: got 0x%08x\n", bad,
                    rd[bad]);
            rc = -1;
            break;
        }
    }

cleanup:
    MC_TEST_MUST(mc_free(ctx, wc));
    MC_TEST_MUST(mc_free(ctx, dev));
    MC_TEST_MUST(mc_free(ctx, rd));
    return rc;
}

static int test_managed_roundtrip(mc_ctx_t *ctx) {
    static const size_t sizes[] = {1000, 1u << 20, (2u << 20) + 4096};
    int rc = 0;

    for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]) && rc == 0; k++) {
        size_t n = sizes[k];
        unsigned char *src = nullptr;
        unsigned char *dst = nullptr;
        void *dev = nullptr;
        mc_status_t st = mc_malloc_managed(ctx, n, (void **)&src);

        if (st == MC_OK) {
            st = mc_malloc_managed(ctx, n, (void **)&dst);
        }

        if (st == MC_OK) {
            st = mc_malloc_device(ctx, n, &dev);
        }

        if (st != MC_OK || src == nullptr || dst == nullptr || dev == nullptr) {
            fprintf(stderr, "test_managed_roundtrip: alloc of %zu failed: %s\n", n,
                    mc_status_name(st));
            rc = -1;
        }

        /* Advice is only a hint: the copies below must hold either way. */
        if (rc == 0) {
            int32_t ordinal = -1;
            int preferred = -2;
            mc_mem_location_t here = {MC_MEM_LOCATION_TYPE_DEVICE, 0};

            MC_TEST_MUST(
                mc_pointer_get_attribute(ctx, src, MC_POINTER_ATTR_DEVICE_ORDINAL, &ordinal));
            here.id = ordinal;
            if (mc_mem_advise(ctx, src, n, MC_MEM_ADVISE_SET_PREFERRED_LOCATION, here) != MC_OK ||
                mc_mem_range_get_attribute(ctx, &preferred, sizeof(preferred),
                                           MC_MEM_RANGE_ATTR_PREFERRED_LOCATION, src, n) != MC_OK ||
                preferred != ordinal) {
                fprintf(stderr, "test_managed_roundtrip: advice on %zu read back %d, not %d\n", n,
                        preferred, ordinal);
                rc = -1;
            }
        }

        for (size_t i = 0; rc == 0 && i < n; i++) {
            src[i] = (unsigned char)(i * 7 + k);
            dst[i] = 0;
        }

        /* Move the source to the GPU before copying from it. */
        mc_mem_location_t gpu = {MC_MEM_LOCATION_TYPE_DEVICE, -1};
        MC_TEST_MUST(mc_pointer_get_attribute(ctx, src, MC_POINTER_ATTR_DEVICE_ORDINAL, &gpu.id));
        if (rc == 0 && (mc_mem_prefetch(ctx, src, n, gpu, nullptr) != MC_OK ||
                        mc_stream_synchronize(ctx, nullptr) != MC_OK)) {
            fprintf(stderr, "test_managed_roundtrip: prefetch of %zu failed\n", n);
            rc = -1;
        }

        if (rc == 0 &&
            (mc_memcpy(ctx, dev, src, n) != MC_OK || mc_memcpy(ctx, dst, dev, n) != MC_OK)) {
            fprintf(stderr, "test_managed_roundtrip: mc_memcpy of %zu failed\n", n);
            rc = -1;
        }

        if (rc == 0 && memcmp(src, dst, n) != 0) {
            fprintf(stderr, "test_managed_roundtrip: %zu bytes came back different\n", n);
            rc = -1;
        }

        MC_TEST_MUST(mc_free(ctx, dev));
        MC_TEST_MUST(mc_free(ctx, dst));
        MC_TEST_MUST(mc_free(ctx, src));
    }

    return rc;
}

static int test_free_async_stream_gone(mc_ctx_t *ctx) {
    mc_stream_t *s = nullptr;
    void *p = nullptr;
    mc_status_t st;

    MC_TEST_MUST(mc_stream_create(ctx, &s));
    MC_TEST_MUST(mc_malloc_device(ctx, 1u << 20, &p));
    MC_TEST_MUST(mc_free_async(ctx, p, s));
    MC_TEST_MUST(mc_stream_destroy(ctx, s));
    st = mc_stream_synchronize(ctx, nullptr);
    if (st != MC_OK) {
        fprintf(stderr, "test_free_async_stream_gone: synchronize returned %s\n",
                mc_status_name(st));
        return -1;
    }

    return 0;
}

/* Copy `n` bytes from src + so to dst + do, both device buffers of `cap` bytes
 * seeded from `pattern` and zero, and check dst against what it must hold. */
static int check_d2d(mc_ctx_t *ctx, uint8_t *h, const uint8_t *pattern, void *src, void *dst,
                     size_t cap, size_t so, size_t dof, size_t n) {
    MC_TEST_MUST(mc_memcpy(ctx, src, pattern, cap));
    memset(h, 0, cap);
    MC_TEST_MUST(mc_memcpy(ctx, dst, h, cap));
    MC_TEST_MUST(mc_memcpy(ctx, (uint8_t *)dst + dof, (uint8_t *)src + so, n));
    MC_TEST_MUST(mc_memcpy(ctx, h, dst, cap));

    for (size_t i = 0; i < cap; i++) {
        uint8_t want = i >= dof && i < dof + n ? pattern[so + i - dof] : 0;

        if (h[i] != want) {
            fprintf(stderr,
                    "test_d2d: %zu bytes from +%zu to +%zu: byte %zu is 0x%02x, not 0x%02x\n", n,
                    so, dof, i, h[i], want);
            return -1;
        }
    }

    return 0;
}

static int test_d2d(mc_ctx_t *ctx) {
    static const size_t offsets[] = {0, 1, 4, 8, 16};
    static const size_t lengths[] = {1, 15, 16, 17, 4099, 65536 + 7};
    const size_t cap = 65536 + 64;
    uint8_t *pattern = nullptr;
    uint8_t *h = nullptr;
    void *src = nullptr;
    void *dst = nullptr;
    int rc = 0;

    MC_TEST_MUST(mc_malloc_host(ctx, cap, (void **)&pattern));
    MC_TEST_MUST(mc_malloc_host(ctx, cap, (void **)&h));
    MC_TEST_MUST(mc_malloc_device(ctx, cap, &src));
    MC_TEST_MUST(mc_malloc_device(ctx, cap, &dst));
    for (size_t i = 0; i < cap; i++) {
        pattern[i] = (uint8_t)(i * 131 + 7);
    }

    for (size_t a = 0; rc == 0 && a < 5; a++) {
        for (size_t b = 0; rc == 0 && b < 5; b++) {
            for (size_t l = 0; rc == 0 && l < 6; l++) {
                rc = check_d2d(ctx, h, pattern, src, dst, cap, offsets[a], offsets[b], lengths[l]);
            }
        }
    }

    MC_TEST_MUST(mc_free(ctx, dst));
    MC_TEST_MUST(mc_free(ctx, src));
    MC_TEST_MUST(mc_free(ctx, h));
    MC_TEST_MUST(mc_free(ctx, pattern));
    return rc;
}

static int check_h2d(mc_ctx_t *ctx, uint8_t *h, const uint8_t *pattern, void *dst, size_t cap,
                     size_t dof, size_t n) {
    memset(h, 0, cap);
    MC_TEST_MUST(mc_memcpy(ctx, dst, h, cap));
    MC_TEST_MUST(mc_memcpy(ctx, (uint8_t *)dst + dof, pattern, n));
    MC_TEST_MUST(mc_memcpy(ctx, h, dst, cap));
    for (size_t i = 0; i < cap; i++) {
        uint8_t want = i >= dof && i < dof + n ? pattern[i - dof] : 0;

        if (h[i] != want) {
            fprintf(stderr, "test_h2d_inline: %zu bytes to +%zu: byte %zu is 0x%02x, not 0x%02x\n",
                    n, dof, i, h[i], want);
            return -1;
        }
    }

    return 0;
}

static int test_h2d_inline(mc_ctx_t *ctx) {
    static const size_t offsets[] = {0, 1, 4};
    static const size_t lengths[] = {1, 3, 4, 24575, 24576, 24577, 65536 + 3};
    const size_t cap = 65536 + 64;
    uint8_t *pattern = nullptr;
    uint8_t *h = nullptr;
    void *dst = nullptr;
    int rc = 0;

    MC_TEST_MUST(mc_malloc_host(ctx, cap, (void **)&pattern));
    MC_TEST_MUST(mc_malloc_host(ctx, cap, (void **)&h));
    MC_TEST_MUST(mc_malloc_device(ctx, cap, &dst));
    for (size_t i = 0; i < cap; i++) {
        pattern[i] = (uint8_t)(i * 137 + 11);
    }

    for (size_t o = 0; rc == 0 && o < sizeof(offsets) / sizeof(offsets[0]); o++) {
        for (size_t l = 0; rc == 0 && l < sizeof(lengths) / sizeof(lengths[0]); l++) {
            rc = check_h2d(ctx, h, pattern, dst, cap, offsets[o], lengths[l]);
        }
    }

    MC_TEST_MUST(mc_free(ctx, dst));
    MC_TEST_MUST(mc_free(ctx, h));
    MC_TEST_MUST(mc_free(ctx, pattern));
    return rc;
}

static int test_host_to_host(mc_ctx_t *ctx) {
    const size_t n = 8u << 20;
    uint8_t *a = nullptr;
    uint8_t *b = nullptr;
    uint8_t *c = nullptr;
    void *dev = nullptr;
    mc_stream_t *s = nullptr;
    int rc = 0;

    MC_TEST_MUST(mc_malloc_host(ctx, n, (void **)&a));
    MC_TEST_MUST(mc_malloc_host(ctx, n, (void **)&b));
    MC_TEST_MUST(mc_malloc_host(ctx, n, (void **)&c));
    MC_TEST_MUST(mc_malloc_device(ctx, n, &dev));
    MC_TEST_MUST(mc_stream_create(ctx, &s));
    memset(a, 0x5a, n);
    memset(b, 0, n);
    memset(c, 0, n);
    MC_TEST_MUST(mc_memcpy(ctx, dev, a, n));

    /* b fills from the device on the GPU; the CPU copy of b into c behind it
     * must see the device's bytes, not b's zeros. */
    MC_TEST_MUST(mc_memcpy_async(ctx, b, dev, n, s));
    MC_TEST_MUST(mc_memcpy_async(ctx, c, b, n, s));
    MC_TEST_MUST(mc_stream_synchronize(ctx, s));
    for (size_t i = 0; i < n; i++) {
        if (c[i] != 0x5a) {
            fprintf(stderr, "test_host_to_host: byte %zu is 0x%02x, not 0x5a\n", i, c[i]);
            rc = -1;
            break;
        }
    }

    MC_TEST_MUST(mc_stream_destroy(ctx, s));
    MC_TEST_MUST(mc_free(ctx, dev));
    MC_TEST_MUST(mc_free(ctx, c));
    MC_TEST_MUST(mc_free(ctx, b));
    MC_TEST_MUST(mc_free(ctx, a));
    return rc;
}

int main(int argc, char **argv) {
    mc_ctx_t *ctx = nullptr;
    int device = 0;

    argc = mc_test_extract_device(argc, argv, &device);
    if (argc < 0) {
        return 2;
    }

    mc_init_params_t params = {.size = sizeof(mc_init_params_t), .device = device};
    if (mc_init_ex(&ctx, &params) != MC_OK) {
        fprintf(stderr, "mc_init failed\n");
        return 1;
    }

    printf("mc_init ok\n");

    if (test_wc_roundtrip(ctx) != 0) {
        MC_TEST_MUST(mc_fini(ctx));
        return 3;
    }

    printf("wc roundtrip ok\n");

    if (test_managed_roundtrip(ctx) != 0) {
        MC_TEST_MUST(mc_fini(ctx));
        return 4;
    }

    printf("managed roundtrip ok\n");

    if (test_free_async_stream_gone(ctx) != 0) {
        MC_TEST_MUST(mc_fini(ctx));
        return 5;
    }

    printf("free_async on a destroyed stream ok\n");

    if (test_d2d(ctx) != 0) {
        MC_TEST_MUST(mc_fini(ctx));
        return 6;
    }

    printf("device-to-device copies ok\n");

    if (test_h2d_inline(ctx) != 0) {
        MC_TEST_MUST(mc_fini(ctx));
        return 7;
    }

    printf("host-to-device copies around the inline limit ok\n");

    if (test_host_to_host(ctx) != 0) {
        MC_TEST_MUST(mc_fini(ctx));
        return 8;
    }

    printf("host-to-host copy behind GPU work ok\n");

    MC_TEST_MUST(mc_fini(ctx));
    return 0;
}
