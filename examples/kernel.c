/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * kernel.c — load a cubin and launch a kernel, as cuModuleLoadData,
 * cuModuleGetFunction and cuLaunchKernel.  The cubin is examples/vec_add.cu
 * compiled for this GPU (nvcc -cubin -arch=sm_<N>); the build puts
 * vec_add.sm_<N>.cubin beside this program, or give its path as the argument.
 */
#include <mc/mc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(call)                                                                                \
    do {                                                                                           \
        mc_status_t s_ = (call);                                                                   \
        if (s_ != MC_OK) {                                                                         \
            fprintf(stderr, "%s: %s\n", #call, mc_status_name(s_));                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

enum { N = 1 << 16 };

static void *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    rewind(f);
    void *buf = malloc(*len);
    if (buf && fread(buf, 1, *len, f) != *len) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    return buf;
}

int main(int argc, char **argv) {
    mc_ctx_t *ctx;
    int sm = 0;
    CHECK(mc_init(&ctx));
    CHECK(mc_sm_version(ctx, &sm));

    char path[4096];
    const char *slash = strrchr(argv[0], '/');
    if (argc > 1)
        snprintf(path, sizeof(path), "%s", argv[1]);
    else if (slash) /* beside this program */
        snprintf(path, sizeof(path), "%.*s/vec_add.sm_%d.cubin", (int)(slash - argv[0]), argv[0], sm);
    else
        snprintf(path, sizeof(path), "vec_add.sm_%d.cubin", sm);
    size_t len = 0;
    void *image = read_file(path, &len);
    if (!image) {
        fprintf(stderr, "cannot read %s\n", path);
        return 1;
    }

    mc_module_t *module;
    mc_function_t *vec_add;
    CHECK(mc_module_load_data(ctx, image, len, &module));
    free(image);
    CHECK(mc_module_get_function(module, "vec_add", &vec_add));

    float *a, *b, *c;
    void *da, *db, *dc;
    CHECK(mc_malloc_host(ctx, N * sizeof(float), (void **)&a));
    CHECK(mc_malloc_host(ctx, N * sizeof(float), (void **)&b));
    CHECK(mc_malloc_host(ctx, N * sizeof(float), (void **)&c));
    CHECK(mc_malloc_device(ctx, N * sizeof(float), &da));
    CHECK(mc_malloc_device(ctx, N * sizeof(float), &db));
    CHECK(mc_malloc_device(ctx, N * sizeof(float), &dc));
    for (int i = 0; i < N; i++) {
        a[i] = (float)i;
        b[i] = 2.0f * (float)i;
    }
    CHECK(mc_memcpy(ctx, da, a, N * sizeof(float)));
    CHECK(mc_memcpy(ctx, db, b, N * sizeof(float)));

    int n = N;
    void *params[] = {&da, &db, &dc, &n};
    CHECK(mc_launch_kernel(vec_add, N / 256, 1, 1, 256, 1, 1, 0, NULL, params));
    CHECK(mc_memcpy(ctx, c, dc, N * sizeof(float))); /* ordered after the launch */

    for (int i = 0; i < N; i++) {
        if (c[i] != 3.0f * (float)i) {
            fprintf(stderr, "c[%d] = %f\n", i, (double)c[i]);
            return 1;
        }
    }
    CHECK(mc_module_unload(module));
    CHECK(mc_free(ctx, dc));
    CHECK(mc_free(ctx, db));
    CHECK(mc_free(ctx, da));
    CHECK(mc_free(ctx, c));
    CHECK(mc_free(ctx, b));
    CHECK(mc_free(ctx, a));
    CHECK(mc_fini(ctx));
    printf("PASS\n");
    return 0;
}
