/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pool_track.mc.c — mem_pool_track.c against libmc.
 *
 *   cuMemAllocFromPoolAsync  ->  mc_malloc_from_pool_async
 *   cuMemFreeAsync           ->  mc_free_async
 *   cuMemcpyDtoDAsync        ->  mc_memcpy_async
 *   cuCtxSynchronize         ->  mc_stream_synchronize on each live stream
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <time.h>

#define MIB(n) ((size_t)(n) << 20)
#define BUSY MIB(512)

static mc_ctx_t *ctx;
static void *src;
static void *dst;
static mc_stream_t *live[8];
static int n_live;

static void sync_all(void) {
    PARITY_CHECK(mc_stream_synchronize(ctx, nullptr) == MC_OK);
    for (int i = 0; i < n_live; i++) {
        if (live[i] != nullptr) {
            PARITY_CHECK(mc_stream_synchronize(ctx, live[i]) == MC_OK);
        }
    }
}

static mc_stream_t *stream(void) {
    mc_stream_t *s;

    PARITY_CHECK(mc_stream_create(ctx, &s) == MC_OK);
    live[n_live++] = s;
    return s;
}

/* Spin 100 ms, long past a 1 MiB copy: the GPU is idle afterwards. */
static void wait_idle(void) {
    struct timespec t0;
    struct timespec t;

    timespec_get(&t0, TIME_UTC);
    do {
        timespec_get(&t, TIME_UTC);
    } while ((t.tv_sec - t0.tv_sec) * 1000000000L + (t.tv_nsec - t0.tv_nsec) < 100000000L);
}

/* A copy on s, then the GPU idle, so reuse does not depend on timing. */
static void work(const char *label, mc_stream_t *s) {
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_memcpy_async(ctx, dst, src, MIB(1), s) == MC_OK);
    }

    wait_idle();
}

static void *alloc(const char *label, mc_mem_pool_t *pool, mc_stream_t *s) {
    void *p;

    PARITY_SECTION(label) {
        /* The NULL is the measured outcome; its status is not printed here. */
        (void)mc_malloc_from_pool_async(pool, MIB(1), s, &p);
    }

    PARITY_CHECK(p != nullptr);
    printf("%s -> %p\n", label, p);
    return p;
}

static void release(const char *label, void *p, mc_stream_t *s) {
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_free_async(ctx, p, s) == MC_OK);
    }
}

static void sync(const char *label, mc_stream_t *s) {
    PARITY_SECTION(label) {
        PARITY_CHECK(mc_stream_synchronize(ctx, s) == MC_OK);
    }
}

static void set_int(mc_mem_pool_t *pool, mc_mem_pool_attr_t attr, int v) {
    PARITY_CHECK(mc_mem_pool_set_attribute(pool, attr, &v) == MC_OK);
}

static void opportunistic(const char *name, mc_mem_pool_t *pool, mc_stream_t *s, mc_stream_t *s2,
                          int after) {
    char l[96];
    void *p;
    void *q;

    snprintf(l, sizeof l, "opportunistic/%s/alloc-s", name);
    p = alloc(l, pool, s);
    snprintf(l, sizeof l, "opportunistic/%s/work-before-free", name);
    work(l, s);
    snprintf(l, sizeof l, "opportunistic/%s/free-s", name);
    release(l, p, s);
    if (after == 1) {
        snprintf(l, sizeof l, "opportunistic/%s/work-after-free", name);
        work(l, s);
    } else if (after == 2) {
        snprintf(l, sizeof l, "opportunistic/%s/sync-s", name);
        sync(l, s);
    }

    wait_idle();
    snprintf(l, sizeof l, "opportunistic/%s/alloc-s2", name);
    q = alloc(l, pool, s2);
    snprintf(l, sizeof l, "cuMemAllocFromPoolAsync/opportunistic/%s", name);
    PARITY_RESULT(l, "%s", q == p ? "reused" : "not reused");
    PARITY_CHECK(mc_free_async(ctx, q, s2) == MC_OK);
    sync_all();
}

static void retire(const char *name, const mc_mem_pool_props_t *props, mc_stream_t *s,
                   mc_stream_t *s2, bool sent, bool trim) {
    mc_status_t rc;
    mc_mem_pool_t *pool;
    char l[96];
    void *p;

    rc = mc_mem_pool_create(ctx, props, &pool);
    PARITY_CHECK(rc == MC_OK && pool != nullptr);
    snprintf(l, sizeof l, "retire/%s/alloc-s", name);
    p = alloc(l, pool, s);
    snprintf(l, sizeof l, "retire/%s/work-before-free", name);
    work(l, s);
    snprintf(l, sizeof l, "retire/%s/free-s", name);
    release(l, p, s);
    if (sent) {
        snprintf(l, sizeof l, "retire/%s/work-after-free", name);
        work(l, s);
    }

    wait_idle();
    snprintf(l, sizeof l, "retire/%s/%s", name, trim ? "trim" : "sync-s2");
    PARITY_SECTION(l) {
        if (trim) {
            PARITY_CHECK(mc_mem_pool_trim_to(pool, 0) == MC_OK);
        } else {
            PARITY_CHECK(mc_stream_synchronize(ctx, s2) == MC_OK);
        }
    }

    snprintf(l, sizeof l, "retire/%s/sync-s", name);
    sync(l, s);
    PARITY_CHECK(mc_mem_pool_destroy(pool) == MC_OK);
}

int main(void) {
    mc_status_t rc;
    mc_stream_t *a;
    mc_stream_t *b;
    mc_stream_t *c;
    mc_stream_t *d;
    mc_stream_t *e;
    mc_stream_t *f;
    mc_mem_pool_t *def;
    mc_mem_pool_t *mine;
    mc_mem_pool_props_t props = {};
    void *p[16] = {};
    void *busy[2];

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);
    a = stream();
    b = stream();
    rc = mc_malloc_device(ctx, MIB(1), &src);
    PARITY_CHECK(rc == MC_OK && src != nullptr);
    rc = mc_malloc_device(ctx, MIB(1), &dst);
    PARITY_CHECK(rc == MC_OK && dst != nullptr);
    rc = mc_malloc_device(ctx, BUSY, &busy[0]);
    PARITY_CHECK(rc == MC_OK && busy[0] != nullptr);
    rc = mc_malloc_device(ctx, BUSY, &busy[1]);
    PARITY_CHECK(rc == MC_OK && busy[1] != nullptr);
    rc = mc_device_mem_pool(ctx, &def);
    PARITY_CHECK(rc == MC_OK && def != nullptr);
    work("work/a/before", a);
    PARITY_CHECK(mc_stream_synchronize(ctx, a) == MC_OK);

    p[0] = alloc("alloc/a/1", def, a);
    work("work/a/after-alloc", a);
    release("free/a/1", p[0], a);
    work("work/a/after-free-1", a);
    work("work/a/again", a);
    p[1] = alloc("alloc/a/2", def, a);
    p[2] = alloc("alloc/a/3", def, a);
    release("free/a/2", p[1], a);
    release("free/a/3", p[2], a);
    work("work/a/after-free-2-3", a);

    p[3] = alloc("alloc/b/1", def, b);
    release("free/b/1", p[3], b);
    work("work/b/after-free-1", b);

    p[4] = alloc("alloc/a/4", def, a);
    release("free/a/4", p[4], a);
    sync("sync/a/after-free-4", a);
    work("work/a/after-sync", a);

    p[5] = alloc("alloc/null/1", def, nullptr);
    release("free/null/1", p[5], nullptr);
    work("work/null/after-free-1", nullptr);

    rc = mc_mem_pool_create(ctx, &props, &mine);
    PARITY_CHECK(rc == MC_OK && mine != nullptr);
    p[6] = alloc("alloc/a/pool", mine, a);
    release("free/a/pool", p[6], a);
    work("work/a/after-free-pool", a);

    c = stream();
    p[7] = alloc("alloc/c/1", def, c);
    release("free/c/1", p[7], c);
    work("work/c/after-free-1", c);
    PARITY_CHECK(mc_stream_synchronize(ctx, c) == MC_OK);
    PARITY_SECTION("cuStreamDestroy/c") {
        PARITY_CHECK(mc_stream_destroy(ctx, c) == MC_OK);
    }

    live[n_live - 1] = nullptr;
    d = stream();
    p[8] = alloc("alloc/d/1", def, d);
    release("free/d/1", p[8], d);
    work("work/d/after-free-1", d);

    e = stream();
    f = stream();
    p[9] = alloc("alloc/e/1", def, e);
    work("work/e/after-alloc", e);
    p[10] = alloc("alloc/f/1", def, f);
    release("free/f/1", p[10], f);
    work("work/f/after-free-1", f);
    release("free/e/1", p[9], e);
    work("work/e/after-free-1", e);
    sync_all();
    PARITY_CHECK(mc_mem_pool_destroy(mine) == MC_OK);

    set_int(def, MC_MEM_POOL_ATTR_REUSE_FOLLOW_EVENT_DEPENDENCIES, 0);
    set_int(def, MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES, 0);
    set_int(def, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 1);
    opportunistic("unsent", def, e, f, 0);
    opportunistic("sent", def, e, f, 1);
    opportunistic("synced", def, e, f, 2);

    props.max_size = MIB(32);
    rc = mc_mem_pool_create(ctx, &props, &mine);
    PARITY_CHECK(rc == MC_OK && mine != nullptr);
    set_int(mine, MC_MEM_POOL_ATTR_REUSE_FOLLOW_EVENT_DEPENDENCIES, 0);
    set_int(mine, MC_MEM_POOL_ATTR_REUSE_ALLOW_OPPORTUNISTIC, 0);
    set_int(mine, MC_MEM_POOL_ATTR_REUSE_ALLOW_INTERNAL_DEPENDENCIES, 1);
    PARITY_SECTION("internal/alloc-e") {
        rc = mc_malloc_from_pool_async(mine, MIB(32), e, &p[11]);
    }

    PARITY_SECTION("internal/busy-e") {
        PARITY_CHECK(mc_memcpy_async(ctx, busy[1], busy[0], BUSY, e) == MC_OK);
    }

    release("internal/free-e", p[11], e);
    PARITY_SECTION("internal/alloc-f") {
        rc = mc_malloc_from_pool_async(mine, MIB(32), f, &p[12]);
    }

    /* A failed mc_malloc_from_pool_async names its status in the result. */
    PARITY_RESULT("cuMemAllocFromPoolAsync/internal/alloc-f", "%s %s", parity_mc_status(rc),
                  p[12] == p[11] ? "reused" : "not reused");
    work("internal/work-f", f);
    sync_all();

    props.max_size = 0;
    retire("trim-unsent", &props, e, f, false, true);
    retire("trim-sent", &props, e, f, true, true);
    retire("sync-other-unsent", &props, e, f, false, false);
    retire("sync-other-sent", &props, e, f, true, false);

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
