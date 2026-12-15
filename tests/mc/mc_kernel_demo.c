/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_kernel_demo.c — load a cubin and launch its kernels.
 *
 * Loads mc_test_kernels.sm_<N>.cubin from beside the executable (built from
 * tests/kernels/mc_test_kernels.cu when nvcc is available) and checks:
 *
 *   1. vec_add over 1M elements: copies, a launch and a copy back, all
 *      queued on one stream, in order across its copy and compute channels.
 *   2. block_sum: static and dynamic shared memory, barriers, gridDim.
 *   3. add_one 1000 times on one stream: more launches than the channel ring
 *      holds, so the QMD and CB0 slots are reused.
 *   4. A kernel on one stream feeding a copy on another through an event.
 *   5. Refusals: local memory, an oversized block, an unknown kernel, a
 *      cubin for another SM.
 *   6. A kernel that runs 3 s: synchronize waits for it, as libcuda does,
 *      rather than reporting a stall as a timeout.
 *   7. A kernel that stores to an unmapped address, then one that traps: RM
 *      tears the channel down, and synchronize reports MC_EILLEGAL_ADDRESS and
 *      MC_ELAUNCH_FAILED, as libcuda, instead of waiting forever.  The fault
 *      poisons the context, as libcuda's (libcuda-research module/fault):
 *      the query, allocation, stream creation, copy and free after it all
 *      return it.  Each runs in a context of its own, which mc_fini still
 *      releases.
 *
 *     sudo ./build/bin/mc_kernel_demo [--device N]
 *
 * Exit codes: 0 = PASS, 1 = check failure, 2 = CLI error, 3 = setup failure.
 */
#include "mc_test_helpers.h"

#include <mc/mc.h>

#include <libgen.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define N (1u << 20)
#define BLOCK 256u
#define LAUNCHES 1000u

#define CHECK(call)                                                                                \
    do {                                                                                           \
        mc_status_t _e = (call);                                                                   \
        if (_e != MC_OK) {                                                                         \
            printf("FAIL: %s returned %d at line %d\n", #call, (int)_e, __LINE__);                 \
            rc = 1;                                                                                \
            goto out;                                                                              \
        }                                                                                          \
    } while (0)

#define EXPECT(cond, ...)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL: " __VA_ARGS__);                                                          \
            printf("\n");                                                                          \
            rc = 1;                                                                                \
            goto out;                                                                              \
        }                                                                                          \
    } while (0)

/* Read mc_test_kernels.sm_<sm>.cubin from beside this executable. */
static void *read_cubin(int sm, size_t *len) {
    char exe[PATH_MAX];
    char path[PATH_MAX + 64];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    FILE *f;
    void *buf = nullptr;
    long size;

    if (n < 0) {
        return nullptr;
    }

    exe[n] = 0;
    snprintf(path, sizeof(path), "%s/mc_test_kernels.sm_%d.cubin", dirname(exe), sm);
    f = fopen(path, "rb");
    if (f == nullptr) {
        return nullptr;
    }

    fseek(f, 0, SEEK_END);
    size = ftell(f);
    if (size > 0 && fseek(f, 0, SEEK_SET) == 0) {
        buf = malloc((size_t)size);
        if (buf != nullptr && fread(buf, 1, (size_t)size, f) != (size_t)size) {
            free(buf);
            buf = nullptr;
        }

        *len = (size_t)size;
    }

    fclose(f);
    return buf;
}

int main(int argc, char **argv) {
    mc_init_params_t params = {.size = sizeof(mc_init_params_t)};
    mc_ctx_t *ctx = nullptr;
    mc_module_t *mod = nullptr;
    mc_module_t *other = nullptr;
    mc_function_t *vec_add;
    mc_function_t *block_sum;
    mc_function_t *add_one;
    mc_function_t *uses_local;
    mc_function_t *missing;
    mc_function_t *spin;
    mc_stream_t *a = nullptr;
    mc_stream_t *b = nullptr;
    mc_event_t *ev = nullptr;
    float *ha = nullptr;
    float *hb = nullptr;
    float *hc = nullptr;
    float *da = nullptr;
    float *db = nullptr;
    float *dc = nullptr;
    unsigned *hu = nullptr;
    unsigned *du = nullptr;
    unsigned *dsum = nullptr;
    void *image = nullptr;
    void *other_image = nullptr;
    size_t len = 0;
    size_t other_len = 0;
    size_t i;
    unsigned n = N;
    unsigned blocks = N / BLOCK;
    int rc = 0;
    int sm;

    argc = mc_test_extract_device(argc, argv, &params.device);
    if (argc != 1) {
        return 2;
    }

    if (mc_init_ex(&ctx, &params) != MC_OK) {
        printf("FAIL: mc_init_ex\n");
        return 3;
    }

    if (mc_sm_version(ctx, &sm) != MC_OK) {
        printf("FAIL: mc_sm_version\n");
        return 3;
    }

    image = read_cubin(sm, &len);
    if (image == nullptr) {
        printf("no mc_test_kernels.sm_%d.cubin beside the executable (needs nvcc at build)\n", sm);
        rc = 3;
        goto out;
    }

    CHECK(mc_module_load_data(ctx, image, len, &mod));
    CHECK(mc_module_get_function(mod, "vec_add", &vec_add));
    CHECK(mc_module_get_function(mod, "block_sum", &block_sum));
    CHECK(mc_module_get_function(mod, "add_one", &add_one));
    CHECK(mc_module_get_function(mod, "uses_local", &uses_local));
    CHECK(mc_module_get_function(mod, "spin", &spin));
    CHECK(mc_stream_create(ctx, &a));
    CHECK(mc_stream_create(ctx, &b));
    CHECK(mc_event_create(ctx, &ev, 0));

    CHECK(mc_malloc_host(ctx, N * sizeof(float), (void **)&ha));
    CHECK(mc_malloc_host(ctx, N * sizeof(float), (void **)&hb));
    CHECK(mc_malloc_host(ctx, N * sizeof(float), (void **)&hc));
    CHECK(mc_malloc_host(ctx, N * sizeof(unsigned), (void **)&hu));
    CHECK(mc_malloc_device(ctx, N * sizeof(float), (void **)&da));
    CHECK(mc_malloc_device(ctx, N * sizeof(float), (void **)&db));
    CHECK(mc_malloc_device(ctx, N * sizeof(float), (void **)&dc));
    CHECK(mc_malloc_device(ctx, N * sizeof(unsigned), (void **)&du));
    CHECK(mc_malloc_device(ctx, N * sizeof(unsigned), (void **)&dsum));
    EXPECT(ha && hb && hc && hu && da && db && dc && du && dsum, "allocation");

    /* 1. vec_add, everything on stream a. */
    for (i = 0; i < N; i++) {
        ha[i] = (float)i;
        hb[i] = 2.0f * (float)i;
        hc[i] = -1.0f;
    }

    CHECK(mc_memcpy_async(ctx, da, ha, N * sizeof(float), a));
    CHECK(mc_memcpy_async(ctx, db, hb, N * sizeof(float), a));
    {
        void *args[] = {&da, &db, &dc, &n};
        CHECK(mc_launch_kernel(vec_add, N / BLOCK, 1, 1, BLOCK, 1, 1, 0, a, args));
    }

    CHECK(mc_memcpy_async(ctx, hc, dc, N * sizeof(float), a));
    CHECK(mc_stream_synchronize(ctx, a));
    for (i = 0; i < N; i++) {
        EXPECT(hc[i] == 3.0f * (float)i, "vec_add[%zu] = %f, expected %f", i, hc[i], 3.0 * i);
    }

    printf("vec_add: %u elements ok\n", N);

    /* 2. block_sum: each block's slice of 0..N-1. */
    for (i = 0; i < N; i++) {
        hu[i] = (unsigned)i;
    }

    CHECK(mc_memcpy(ctx, du, hu, N * sizeof(unsigned)));
    {
        void *args[] = {&du, &dsum};
        CHECK(mc_launch_kernel(block_sum, blocks, 1, 1, BLOCK, 1, 1, BLOCK * sizeof(unsigned),
                               nullptr, args));
    }

    CHECK(mc_memcpy(ctx, hu, dsum, blocks * sizeof(unsigned)));
    for (i = 0; i < blocks; i++) {
        unsigned first = (unsigned)(i * BLOCK);
        unsigned want = BLOCK * first + BLOCK * (BLOCK - 1) / 2;

        EXPECT(hu[i] == want, "block_sum[%zu] = %u, expected %u", i, hu[i], want);
    }

    printf("block_sum: %u blocks ok\n", blocks);

    /* 3. add_one, LAUNCHES times on stream b. */
    memset(hu, 0, N * sizeof(unsigned));
    CHECK(mc_memcpy(ctx, du, hu, N * sizeof(unsigned)));
    {
        void *args[] = {&du, &n};
        for (i = 0; i < LAUNCHES; i++) {
            CHECK(mc_launch_kernel(add_one, N / BLOCK, 1, 1, BLOCK, 1, 1, 0, b, args));
        }
    }

    CHECK(mc_memcpy_async(ctx, hu, du, N * sizeof(unsigned), b));
    CHECK(mc_stream_synchronize(ctx, b));
    for (i = 0; i < N; i++) {
        EXPECT(hu[i] == LAUNCHES, "add_one[%zu] = %u, expected %u", i, hu[i], LAUNCHES);
    }

    printf("add_one: %u launches ok\n", LAUNCHES);

    /* 4. A kernel on a, then a copy on b that waits for it. */
    {
        void *args[] = {&du, &n};
        CHECK(mc_launch_kernel(add_one, N / BLOCK, 1, 1, BLOCK, 1, 1, 0, a, args));
    }

    CHECK(mc_event_record(ctx, ev, a));
    CHECK(mc_stream_wait_event(ctx, b, ev));
    CHECK(mc_memcpy_async(ctx, hu, du, N * sizeof(unsigned), b));
    CHECK(mc_stream_synchronize(ctx, b));
    for (i = 0; i < N; i++) {
        EXPECT(hu[i] == LAUNCHES + 1, "cross-stream[%zu] = %u", i, hu[i]);
    }

    printf("kernel on one stream, copy on another: ok\n");

    /* 5. Refusals. */
    {
        void *args[] = {&du, &n};
        EXPECT(mc_launch_kernel(uses_local, 1, 1, 1, 32, 1, 1, 0, nullptr, args) == MC_EUNSUPPORTED,
               "a local-memory kernel was not refused");
        EXPECT(mc_launch_kernel(add_one, 1, 1, 1, 2048, 1, 1, 0, nullptr, args) == MC_EINVAL,
               "a 2048-thread block was not refused");
    }

    EXPECT(mc_module_get_function(mod, "no_such_kernel", &missing) == MC_EINVAL,
           "an unknown kernel was found");
    other_image = read_cubin(sm / 10 == 9 ? 80 : 90, &other_len);
    if (other_image != nullptr) {
        EXPECT(mc_module_load_data(ctx, other_image, other_len, &other) == MC_EARCH,
               "a cubin for another SM major version loaded");
    }

    printf("refusals: ok\n");

    /* 6. Longer than the old 2 s stall limit. */
    {
        unsigned long long ns = 3000000000ULL;
        void *args[] = {&ns, &dsum};

        CHECK(mc_launch_kernel(spin, 1, 1, 1, 1, 1, 1, 0, a, args));
        CHECK(mc_stream_synchronize(ctx, a));
        CHECK(mc_memcpy(ctx, hu, dsum, sizeof(unsigned)));
        EXPECT(hu[0] == 1, "spin did not finish");
    }

    printf("3 s kernel: ok\n");

    /* 7. Faulting kernels, each in a context of its own: a fault poisons it. */
    for (size_t k = 0; k < 2; k++) {
        static const char *const names[] = {"fault", "trap"};
        static const mc_status_t wants[] = {MC_EILLEGAL_ADDRESS, MC_ELAUNCH_FAILED};
        unsigned *bad = (unsigned *)(uintptr_t)0x1000;
        void *store_args[] = {&bad};
        mc_ctx_t *fctx = nullptr;
        mc_module_t *fmod = nullptr;
        mc_function_t *fn = nullptr;
        mc_stream_t *fs = nullptr;
        mc_stream_t *other = nullptr;
        void *fhost = nullptr;
        void *fdev = nullptr;
        void *more = nullptr;
        mc_status_t want = wants[k];
        mc_status_t st;

        CHECK(mc_init_ex(&fctx, &params));
        CHECK(mc_module_load_data(fctx, image, len, &fmod));
        CHECK(mc_module_get_function(fmod, names[k], &fn));
        CHECK(mc_malloc_host(fctx, 4096, &fhost));
        CHECK(mc_malloc_device(fctx, 4096, &fdev));
        CHECK(mc_stream_create(fctx, &fs));
        CHECK(mc_launch_kernel(fn, 1, 1, 1, 1, 1, 1, 0, fs, k == 0 ? store_args : nullptr));
        /* Queued before the fault is seen, the copy waits on it: it is
         * accepted, or refused if the fault came first. */
        st = mc_memcpy_async(fctx, fhost, fdev, 4096, fs);
        EXPECT(st == MC_OK || st == want, "%s: a copy behind the launch returned %d", names[k],
               (int)st);
        st = mc_stream_synchronize(fctx, fs);
        EXPECT(st == want, "%s: synchronize returned %d, expected %d", names[k], (int)st,
               (int)want);
        EXPECT(mc_stream_query(fctx, fs) == want, "%s: query after the fault", names[k]);
        EXPECT(mc_malloc_device(fctx, 4096, &more) == want, "%s: allocation after the fault",
               names[k]);
        EXPECT(mc_stream_create(fctx, &other) == want, "%s: stream creation after the fault",
               names[k]);
        EXPECT(mc_memcpy_async(fctx, fhost, fdev, 4096, fs) == want, "%s: copy after the fault",
               names[k]);
        EXPECT(mc_free(fctx, fdev) == want, "%s: free after the fault", names[k]);
        CHECK(mc_fini(fctx));
        printf("faulting kernel (%s): %s, the context is poisoned\n", names[k],
               mc_status_name(want));
    }

    printf("PASS\n");

out:
    MC_TEST_MUST(mc_event_destroy(ctx, ev));
    MC_TEST_MUST(mc_stream_destroy(ctx, b));
    MC_TEST_MUST(mc_stream_destroy(ctx, a));
    {
        void *bufs[] = {ha, hb, hc, hu, da, db, dc, du, dsum};
        for (i = 0; i < sizeof(bufs) / sizeof(bufs[0]); i++) {
            MC_TEST_MUST(mc_free(ctx, bufs[i]));
        }
    }

    MC_TEST_MUST(mc_module_unload(mod));
    free(image);
    free(other_image);
    MC_TEST_MUST(mc_fini(ctx));
    return rc;
}
