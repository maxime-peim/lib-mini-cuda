/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_claims_alloc.c — libcuda-research's probes/memory/mem_claims_alloc.c against libmc: the
 * allocation claims (cuMemAlloc, cuMemAllocPitch, cuMemAllocManaged, cuMemAllocHost, cuMemFree,
 * cuMemFreeHost, cuMemGetInfo), section for section, label for label.
 *
 *   cuMemAlloc                 ->  mc_malloc_device
 *   cuMemAllocPitch            ->  mc_malloc_pitch
 *   cuMemAllocManaged          ->  mc_malloc_managed
 *   cuMemAllocHost             ->  mc_malloc_host
 *   cuMemFree, cuMemFreeHost   ->  mc_free (libmc has one free for every kind)
 *   cuMemGetAddressRange       ->  mc_mem_get_address_range
 *   cuMemGetInfo               ->  mc_mem_get_info
 *   cuMemHostGetDevicePointer  ->  mc_gpu_va
 *   cuMemcpyHtoD/DtoH          ->  mc_memcpy (both pointers must be in libmc allocations or
 *                                  registered, so the probe's host buffers are registered)
 *   cuMemcpyDtoHAsync          ->  mc_memcpy_async
 *   cuMemcpy2D                 ->  one mc_memcpy per row (libmc has no 2D copy)
 *   cuMemsetD8                 ->  mc_memcpy from a registered buffer of 0x5a (libmc has no memset)
 *   cuMemAllocAsync            ->  mc_malloc_async
 *   cuMemAllocFromPoolAsync    ->  mc_malloc_from_pool_async
 *   cuDeviceGetDefaultMemPool  ->  mc_device_mem_pool
 *   cuDeviceGetAttribute       ->  mc_device_get_attribute
 *   cuStreamCreate/Query/Sync  ->  mc_stream_create / mc_stream_query / mc_stream_synchronize
 *   cuCtxSetCurrent            ->  none: libmc takes the context in each call, so the probe's
 *                                  switches are dropped
 *   CU_MEM_ATTACH_GLOBAL, CU_STREAM_NON_BLOCKING  ->  no argument: libmc has neither flag
 *
 * A libmc refusal where the probe expects success does not stop the run: it is printed on stderr
 * and the probe goes on, so every section runs and every result is printed.  The probe's own
 * PARITY_CHECK_CU calls are the same, and so are the abort-on-failure checks of the setup calls
 * the probe makes and libmc makes too.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#define MIB(n) ((size_t)(n) << 20)
#define KIB(n) ((size_t)(n) << 10)

/* CU_DEVICE_ATTRIBUTE_* numbers from cuda.h. */
#define CU_DEVICE_ATTRIBUTE_TEXTURE_PITCH_ALIGNMENT 51
#define CU_DEVICE_ATTRIBUTE_MANAGED_MEMORY 83

/* Pageable host memory: libmc copies only memory it knows, so these are registered with each
 * context that copies through them (main). */
static unsigned char buf[KIB(64)];
static unsigned char pattern[KIB(64)]; /* the 0x5a fill cuMemsetD8 writes */
static int vstage;                     /* the source of each element write in pitch_claims */
static int host[10][100];              /* the destination of the 2D copy in pitch_claims */

/* A refusal the probe does not expect is a result, not a reason to stop: report it on stderr and
 * carry on, so the remaining sections run. */
static void expect(mc_status_t rc, const char *what) {
    if (rc != MC_OK) {
        fprintf(stderr, "parity: %s: %s\n", what, parity_mc_status(rc));
    }
}

/* What a buffer holds: all zero, all 0x5a (the pattern written before a free),
 * or anything else. */
static const char *content(const unsigned char *b, size_t n) {
    size_t zeros = 0;
    size_t fives = 0;

    for (size_t i = 0; i < n; i++) {
        zeros += b[i] == 0;
        fives += b[i] == 0x5a;
    }

    return zeros == n ? "zero" : fives == n ? "residue-0x5a" : "mixed";
}

static const char *state(mc_status_t rc) {
    return parity_mc_status(rc);
}

/* cuMemAlloc: a fresh allocation's contents, a reallocation after a free, and
 * the two refusals. */
static void alloc_claims(mc_ctx_t *ctx) {
    void *p = nullptr;
    void *q = nullptr;
    mc_status_t rc;

    PARITY_SECTION("cuMemAlloc/not-cleared/fresh") {
        rc = mc_malloc_device(ctx, KIB(64), &p);
    }

    expect(rc, "cuMemAlloc/not-cleared/fresh");
    expect(mc_memcpy(ctx, buf, p, KIB(64)), "read fresh");
    PARITY_RESULT("cuMemAlloc/not-cleared/fresh", "content %s", content(buf, KIB(64)));

    expect(mc_memcpy(ctx, p, pattern, KIB(64)), "write 0x5a"); /* cuMemsetD8(p, 0x5a, 64 KiB) */
    expect(mc_memcpy(ctx, buf, p, KIB(64)), "read written");
    PARITY_RESULT("cuMemAlloc/not-cleared/written", "content %s", content(buf, KIB(64)));
    expect(mc_free(ctx, p), "cuMemFree");
    PARITY_SECTION("cuMemAlloc/not-cleared/residue") {
        rc = mc_malloc_device(ctx, KIB(64), &q);
    }

    expect(rc, "cuMemAlloc/not-cleared/residue");
    expect(mc_memcpy(ctx, buf, q, KIB(64)), "read residue");
    PARITY_RESULT("cuMemAlloc/not-cleared/residue", "content %s", content(buf, KIB(64)));
    PARITY_RESULT("cuMemAlloc/not-cleared/residue/same-block", "equal %d", q == p);
    expect(mc_free(ctx, q), "cuMemFree");

    q = nullptr;
    PARITY_SECTION("cuMemAlloc/zero") {
        rc = mc_malloc_device(ctx, 0, &q);
    }

    PARITY_RESULT("cuMemAlloc/zero", "%s", state(rc));
    if (rc == MC_OK) {
        expect(mc_free(ctx, q), "cuMemFree");
    }

    q = nullptr;
    PARITY_SECTION("cuMemAlloc/out-of-memory") {
        rc = mc_malloc_device(ctx, (size_t)32 << 30, &q);
    }

    PARITY_RESULT("cuMemAlloc/out-of-memory", "%s", state(rc));
    if (rc == MC_OK) {
        expect(mc_free(ctx, q), "cuMemFree");
    }
}

/* cuMemAllocPitch: coverage, the element formula, padding, texture alignment
 * and the refusal. */
static void pitch_claims(mc_ctx_t *ctx, int dev) {
    static const struct {
        const char *label;
        size_t width;
    } rows[] = {
        {"cuMemAllocPitch/row-alignment/1", 1},
        {"cuMemAllocPitch/row-alignment/400", 400},
        {"cuMemAllocPitch/row-alignment/513", 513},
        {"cuMemAllocPitch/row-alignment/4097", 4097},
    };

    void *p = nullptr;
    void *base = nullptr;
    size_t pitch = 0;
    size_t size = 0;
    int texalign = 0;
    int aligned = 0;
    mc_status_t rc;

    PARITY_SECTION("cuMemAllocPitch/at-least") {
        rc = mc_malloc_pitch(ctx, 400, 10, 4, &pitch, &p);
    }

    PARITY_RESULT("cuMemAllocPitch/at-least", "%s pitch %zu", state(rc), pitch);
    PARITY_CHECK(rc == MC_OK);
    expect(mc_mem_get_address_range(ctx, p, &base, &size), "cuMemGetAddressRange");
    PARITY_RESULT("cuMemAllocPitch/at-least/size", "covers-400x10 %d size %zu", size >= 400 * 10,
                  size);

    /* Element (Row, Column) of 4-byte ints at base + Row * pitch + Column * 4:
     * write each through that address, read the rows back with the pitch. */
    {
        int matched = 0;

        for (int r = 0; r < 10; r++) {
            for (int c = 0; c < 100; c++) {
                vstage = r * 1000 + c;
                expect(mc_memcpy(ctx, (char *)p + (size_t)r * pitch + (size_t)c * sizeof(int),
                                 &vstage, sizeof vstage),
                       "element write");
            }
        }

        /* cuMemcpy2D: device rows of 400 bytes, `pitch` apart, to host rows of 400 bytes. */
        for (int r = 0; r < 10; r++) {
            expect(mc_memcpy(ctx, host[r], (char *)p + (size_t)r * pitch, 400), "row copy");
        }

        for (int r = 0; r < 10; r++) {
            for (int c = 0; c < 100; c++) {
                matched += host[r][c] == r * 1000 + c;
            }
        }

        PARITY_RESULT("cuMemAllocPitch/row-address", "matched %d of 1000", matched);
    }

    expect(mc_free(ctx, p), "cuMemFree");

    /* libmc does not source TEXTURE_PITCH_ALIGNMENT (mc_device_get_attribute), so texalign stays
     * 0 and the alignment count stays 0; see the card's Differences. */
    expect(mc_device_get_attribute(&texalign, CU_DEVICE_ATTRIBUTE_TEXTURE_PITCH_ALIGNMENT, dev),
           "texture pitch alignment");
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        void *q = nullptr;
        size_t qpitch = 0;

        PARITY_SECTION(rows[i].label) {
            rc = mc_malloc_pitch(ctx, rows[i].width, 4, 4, &qpitch, &q);
        }

        if (rc == MC_OK) {
            size_t align = qpitch & (~qpitch + 1);

            PARITY_RESULT(rows[i].label, "%s pitch %zu lowest-bit-align %zu padded %d", state(rc),
                          qpitch, align, qpitch != rows[i].width);
            aligned += texalign > 0 && qpitch % (size_t)texalign == 0;
            expect(mc_free(ctx, q), "cuMemFree");
        } else {
            PARITY_RESULT(rows[i].label, "%s", state(rc));
        }
    }

    PARITY_RESULT("cuMemAllocPitch/texture-alignment",
                  "required %d, pitch multiple of it for %d of 4 widths", texalign, aligned);

    p = nullptr;
    PARITY_SECTION("cuMemAllocPitch/out-of-memory") {
        rc = mc_malloc_pitch(ctx, MIB(1), 40000, 4, &pitch, &p);
    }

    PARITY_RESULT("cuMemAllocPitch/out-of-memory", "%s", state(rc));
    if (rc == MC_OK) {
        expect(mc_free(ctx, p), "cuMemFree");
    }
}

/* Content of a managed buffer read from `ctx`'s device. */
static mc_status_t read_on(mc_ctx_t *ctx, const void *p, size_t n) {
    return mc_memcpy(ctx, buf, p, n);
}

static bool host_fill(void *p, unsigned char v, size_t n) {
    memset(p, v, n);
    return true;
}

/* cuMemAllocManaged: the host and device views, the refusal, the attribute
 * and the free calls. */
static void managed_claims(mc_ctx_t *ctx0, mc_ctx_t *ctx1, int dev0, int dev1, int ndev) {
    void *p = nullptr;
    void *q = nullptr;
    size_t size = 0;
    void *base = nullptr;
    mc_status_t rc;
    int managed0 = 0;
    int managed1 = 0;

    PARITY_SECTION("cuMemAllocManaged/2MiB/first") {
        rc = mc_malloc_managed(ctx0, MIB(2), &p);
    }

    PARITY_RESULT("cuMemAllocManaged/2MiB/first", "%s", state(rc));
    PARITY_CHECK(rc == MC_OK);
    expect(mc_mem_get_address_range(ctx0, p, &base, &size), "cuMemGetAddressRange");
    PARITY_RESULT("cuMemAllocManaged/2MiB/range", "size %zu", size);

    /* The host writes a pattern through the returned pointer; the device reads it. */
    for (size_t i = 0; i < KIB(4); i++) {
        ((unsigned char *)p)[i] = (unsigned char)(i & 0xff);
    }

    expect(mc_memcpy(ctx0, buf, p, KIB(4)), "device reads host pattern");
    {
        int same = 1;

        for (size_t i = 0; i < KIB(4); i++) {
            same &= buf[i] == (unsigned char)(i & 0xff);
        }

        PARITY_RESULT("cuMemAllocManaged/2MiB/host-write", "device reads host pattern %d", same);
    }

    expect(mc_device_get_attribute(&managed0, CU_DEVICE_ATTRIBUTE_MANAGED_MEMORY, dev0),
           "managed attribute device 0");
    if (ndev > 1) {
        expect(mc_device_get_attribute(&managed1, CU_DEVICE_ATTRIBUTE_MANAGED_MEMORY, dev1),
               "managed attribute device 1");
    }

    PARITY_RESULT("cuMemAllocManaged/all-gpus/managed-attribute",
                  "devices %d device0 %d device1 %d", ndev, managed0, managed1);

    /* Device 0 and, when present, device 1 each read the buffer through their own context. */
    {
        int same = 1;

        rc = read_on(ctx0, p, KIB(4));
        for (size_t i = 0; i < KIB(4); i++) {
            same &= buf[i] == (unsigned char)(i & 0xff);
        }

        PARITY_RESULT("cuMemAllocManaged/all-gpus/device0", "%s pattern %d", state(rc), same);
    }

    if (ndev > 1) {
        int same = 1;

        rc = read_on(ctx1, p, KIB(4));
        for (size_t i = 0; i < KIB(4); i++) {
            same &= buf[i] == (unsigned char)(i & 0xff);
        }

        PARITY_RESULT("cuMemAllocManaged/all-gpus/device1", "%s pattern %d", state(rc), same);
    } else {
        PARITY_RESULT("cuMemAllocManaged/all-gpus/device1", "no second device");
    }

    expect(mc_free(ctx0, p), "cuMemFree");

    /* Fresh, then the same size again after a host write and a free. */
    p = nullptr;
    expect(mc_malloc_managed(ctx0, MIB(2), &p), "cuMemAllocManaged");
    expect(mc_memcpy(ctx0, buf, p, KIB(64)), "read fresh");
    PARITY_RESULT("cuMemAllocManaged/not-cleared/fresh", "content %s", content(buf, KIB(64)));
    host_fill(p, 0x5a, KIB(64));
    expect(mc_memcpy(ctx0, buf, p, KIB(64)), "read written");
    PARITY_RESULT("cuMemAllocManaged/not-cleared/written", "content %s", content(buf, KIB(64)));
    expect(mc_free(ctx0, p), "cuMemFree");
    q = nullptr;
    expect(mc_malloc_managed(ctx0, MIB(2), &q), "cuMemAllocManaged");
    expect(mc_memcpy(ctx0, buf, q, KIB(64)), "read residue");
    PARITY_RESULT("cuMemAllocManaged/not-cleared/residue", "content %s", content(buf, KIB(64)));
    PARITY_RESULT("cuMemAllocManaged/not-cleared/residue/same-block", "equal %d", q == p);
    expect(mc_free(ctx0, q), "cuMemFree");

    /* cuMemFree and cuMemFreeHost on managed memory: libmc has one free, which takes it. */
    p = nullptr;
    expect(mc_malloc_managed(ctx0, MIB(2), &p), "cuMemAllocManaged");
    PARITY_SECTION("cuMemAllocManaged/free/cuMemFree") {
        rc = mc_free(ctx0, p);
    }

    PARITY_RESULT("cuMemAllocManaged/free/cuMemFree", "%s", state(rc));
    q = nullptr;
    expect(mc_malloc_managed(ctx0, MIB(2), &q), "cuMemAllocManaged");
    PARITY_SECTION("cuMemAllocManaged/free/cuMemFreeHost") {
        rc = mc_free(ctx0, q); /* cuMemFreeHost: libmc has no separate host free */
    }

    PARITY_RESULT("cuMemAllocManaged/free/cuMemFreeHost", "%s", state(rc));
    if (rc != MC_OK) {
        expect(mc_free(ctx0, q), "cuMemFree");
    }

    p = nullptr;
    PARITY_SECTION("cuMemAllocManaged/zero") {
        rc = mc_malloc_managed(ctx0, 0, &p);
    }

    PARITY_RESULT("cuMemAllocManaged/zero", "%s", state(rc));
    if (rc == MC_OK) {
        expect(mc_free(ctx0, p), "cuMemFree");
    }

    p = nullptr;
    PARITY_SECTION("cuMemAllocManaged/out-of-memory") {
        rc = mc_malloc_managed(ctx0, (size_t)32 << 30, &p);
    }

    PARITY_RESULT("cuMemAllocManaged/out-of-memory", "%s", state(rc));
    if (rc == MC_OK) {
        expect(mc_free(ctx0, p), "cuMemFree");
    }

    p = nullptr;
    PARITY_SECTION("cuMemAllocManaged/out-of-memory/1TiB") {
        rc = mc_malloc_managed(ctx0, (size_t)1 << 40, &p);
    }

    PARITY_RESULT("cuMemAllocManaged/out-of-memory/1TiB", "%s", state(rc));
    if (rc == MC_OK) {
        expect(mc_free(ctx0, p), "cuMemFree");
    }
}

/* cuMemAllocHost: contexts, device pointer, and the refusal under an address
 * space limit (run last, see host_out_of_memory). */
static void host_claims(mc_ctx_t *ctx0, mc_ctx_t *ctx1, int ndev) {
    void *h = nullptr;
    void *d = nullptr;
    uint64_t dh = 0;
    mc_status_t rc;

    PARITY_SECTION("cuMemAllocHost/all-contexts") {
        rc = mc_malloc_host(ctx0, KIB(64), &h);
    }

    PARITY_RESULT("cuMemAllocHost/all-contexts", "%s", state(rc));
    PARITY_CHECK(rc == MC_OK);

    expect(mc_gpu_va(ctx0, h, 0, &dh), "cuMemHostGetDevicePointer");
    PARITY_RESULT("cuMemAllocHost/device-pointer", "device0 equal %d", dh == (uintptr_t)h);
    expect(mc_malloc_device(ctx0, KIB(4), &d), "cuMemAlloc");
    PARITY_SECTION("cuMemAllocHost/all-contexts/device0") {
        rc = mc_memcpy(ctx0, d, h, KIB(4));
    }

    PARITY_RESULT("cuMemAllocHost/all-contexts/device0", "%s", state(rc));
    expect(mc_free(ctx0, d), "cuMemFree");

    if (ndev > 1) {
        /* The GPU VA of a host pointer is looked up per context; ctx1 did not allocate h. */
        expect(mc_malloc_device(ctx1, KIB(4), &d), "cuMemAlloc device 1");
        dh = 0;
        expect(mc_gpu_va(ctx1, h, 0, &dh), "cuMemHostGetDevicePointer device 1");
        PARITY_RESULT("cuMemAllocHost/device-pointer/device1", "device1 equal %d",
                      dh == (uintptr_t)h);
        PARITY_SECTION("cuMemAllocHost/all-contexts/device1") {
            rc = mc_memcpy(ctx1, d, h, KIB(4));
        }

        PARITY_RESULT("cuMemAllocHost/all-contexts/device1", "%s", state(rc));
        expect(mc_free(ctx1, d), "cuMemFree device 1");
    } else {
        PARITY_RESULT("cuMemAllocHost/device-pointer/device1", "no second device");
        PARITY_RESULT("cuMemAllocHost/all-contexts/device1", "no second device");
    }

    expect(mc_free(ctx0, h), "cuMemFreeHost");
}

/* The last claim of cuMemAllocHost: OUT_OF_MEMORY.  The address space is
 * capped 64 MiB above its current size, so the 512 MiB request cannot be
 * mapped and nothing is pinned. */
static void host_out_of_memory(mc_ctx_t *ctx) {
    void *h = nullptr;
    struct rlimit old;
    struct rlimit lim;
    unsigned long vm_pages = 0;
    FILE *f;
    mc_status_t rc;

    f = fopen("/proc/self/statm", "r");
    PARITY_CHECK(f != nullptr);
    PARITY_CHECK(fscanf(f, "%lu", &vm_pages) == 1);
    fclose(f);

    PARITY_CHECK(getrlimit(RLIMIT_AS, &old) == 0);
    lim = old;
    lim.rlim_cur = (rlim_t)vm_pages * (rlim_t)sysconf(_SC_PAGESIZE) + MIB(64);
    PARITY_CHECK(setrlimit(RLIMIT_AS, &lim) == 0);
    PARITY_SECTION("cuMemAllocHost/out-of-memory") {
        rc = mc_malloc_host(ctx, MIB(512), &h);
    }

    PARITY_CHECK(setrlimit(RLIMIT_AS, &old) == 0);
    PARITY_RESULT("cuMemAllocHost/out-of-memory", "%s", state(rc));
    if (rc == MC_OK) {
        expect(mc_free(ctx, h), "cuMemFreeHost");
    }
}

/* cuMemFree of a stream-ordered pointer: queue a 256 MiB device-to-host copy,
 * free the victim, then ask whether the stream is still busy. */
static void free_while_busy(mc_ctx_t *ctx, mc_stream_t *s, void *big, void *hbuf, void *victim,
                            const char *label) {
    mc_status_t rc;
    mc_status_t q;

    expect(mc_memcpy_async(ctx, hbuf, big, MIB(256), s), "cuMemcpyDtoHAsync");
    PARITY_SECTION(label) {
        rc = mc_free(ctx, victim);
    }

    PARITY_RESULT(label, "%s", state(rc));
    q = mc_stream_query(ctx, s);
    PARITY_RESULT(label, "stream %s", q == MC_ENOTREADY ? "busy" : q == MC_OK ? "idle" : state(q));
    expect(mc_stream_synchronize(ctx, s), "cuStreamSynchronize");
}

/* cuMemFree on each kind of pointer, and the no-implicit-sync question. */
static void free_claims(mc_ctx_t *ctx, mc_stream_t *s, mc_mem_pool_t *pool) {
    void *p = nullptr;
    void *big = nullptr;
    void *victim = nullptr;
    void *hbuf = nullptr;
    mc_status_t rc;

    expect(mc_malloc_device(ctx, KIB(4), &p), "cuMemAlloc");
    PARITY_SECTION("cuMemFree/cuMemAlloc") {
        rc = mc_free(ctx, p);
    }

    PARITY_RESULT("cuMemFree/cuMemAlloc", "%s", state(rc));

    p = nullptr;
    expect(mc_malloc_async(ctx, KIB(4), s, &p), "cuMemAllocAsync");
    expect(mc_stream_synchronize(ctx, s), "cuStreamSynchronize");
    PARITY_SECTION("cuMemFree/cuMemAllocAsync") {
        rc = mc_free(ctx, p);
    }

    PARITY_RESULT("cuMemFree/cuMemAllocAsync", "%s", state(rc));

    p = nullptr;
    expect(mc_malloc_from_pool_async(pool, KIB(4), s, &p), "cuMemAllocFromPoolAsync");
    expect(mc_stream_synchronize(ctx, s), "cuStreamSynchronize");
    PARITY_SECTION("cuMemFree/cuMemAllocFromPoolAsync") {
        rc = mc_free(ctx, p);
    }

    PARITY_RESULT("cuMemFree/cuMemAllocFromPoolAsync", "%s", state(rc));

    /* Work on the stream: a copy that outlasts the free call. */
    expect(mc_malloc_device(ctx, MIB(256), &big), "cuMemAlloc 256 MiB");
    expect(mc_malloc_host(ctx, MIB(256), &hbuf), "cuMemAllocHost 256 MiB");

    expect(mc_malloc_async(ctx, KIB(4), s, &victim), "cuMemAllocAsync");
    expect(mc_stream_synchronize(ctx, s), "cuStreamSynchronize");
    free_while_busy(ctx, s, big, hbuf, victim, "cuMemFree/async-no-implicit-sync");

    expect(mc_malloc_device(ctx, KIB(4), &victim), "cuMemAlloc");
    free_while_busy(ctx, s, big, hbuf, victim, "cuMemFree/alloc-no-implicit-sync");

    expect(mc_malloc_from_pool_async(pool, KIB(4), s, &victim), "cuMemAllocFromPoolAsync");
    expect(mc_stream_synchronize(ctx, s), "cuStreamSynchronize");
    free_while_busy(ctx, s, big, hbuf, victim, "cuMemFree/pool-no-implicit-sync");

    expect(mc_free(ctx, hbuf), "cuMemFreeHost");
    expect(mc_free(ctx, big), "cuMemFree");
}

/* cuMemFreeHost on a pointer it did not allocate. */
static void free_host_claims(mc_ctx_t *ctx) {
    void *m = malloc(KIB(4));
    mc_status_t rc;

    PARITY_CHECK(m != nullptr);
    PARITY_SECTION("cuMemFreeHost/unknown") {
        rc = mc_free(ctx, m);
    }

    PARITY_RESULT("cuMemFreeHost/unknown", "%s", state(rc));
    if (rc != MC_OK) {
        free(m);
    }
}

/* cuMemGetInfo's free figure around a 1 GiB allocation. */
static void info_claims(mc_ctx_t *ctx) {
    size_t f0 = 0;
    size_t t0 = 0;
    size_t f1 = 0;
    size_t t1 = 0;
    void *p = nullptr;

    PARITY_SECTION("cuMemGetInfo/before") {
        expect(mc_mem_get_info(ctx, &f0, &t0), "cuMemGetInfo");
    }

    expect(mc_malloc_device(ctx, MIB(1024), &p), "cuMemAlloc 1 GiB");
    PARITY_SECTION("cuMemGetInfo/after-1GiB") {
        expect(mc_mem_get_info(ctx, &f1, &t1), "cuMemGetInfo");
    }

    PARITY_RESULT(
        "cuMemGetInfo/after-1GiB", "free dropped %lld MiB, total unchanged %d, total %lld MiB",
        (long long)(((long long)f0 - (long long)f1) >> 20), t0 == t1, (long long)(t0 >> 20));
    expect(mc_free(ctx, p), "cuMemFree");
}

int main(void) {
    mc_ctx_t *ctx0 = nullptr;
    mc_ctx_t *ctx1 = nullptr;
    mc_stream_t *s = nullptr;
    mc_mem_pool_t *pool = nullptr;
    mc_init_params_t on1 = {
        .size = sizeof(mc_init_params_t), .features = PARITY_MC_FEATURES, .device = 1};
    int ndev = 0;

    PARITY_CHECK(parity_mc_init(&ctx0) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&ndev) == MC_OK);
    if (ndev > 1) {
        PARITY_CHECK(mc_init_ex(&ctx1, &on1) == MC_OK);
    }

    PARITY_CHECK(mc_stream_create(ctx0, &s) == MC_OK);
    PARITY_CHECK(mc_device_mem_pool(ctx0, &pool) == MC_OK);

    /* The probe's host buffers, registered with the contexts that copy through them. */
    memset(pattern, 0x5a, sizeof pattern);
    expect(mc_host_register(ctx0, buf, sizeof buf, 0), "register buf");
    expect(mc_host_register(ctx0, pattern, sizeof pattern, 0), "register pattern");
    expect(mc_host_register(ctx0, &vstage, sizeof vstage, 0), "register vstage");
    expect(mc_host_register(ctx0, host, sizeof host, 0), "register host");
    if (ctx1 != nullptr) {
        expect(mc_host_register(ctx1, buf, sizeof buf, 0), "register buf on device 1");
    }

    alloc_claims(ctx0);
    pitch_claims(ctx0, 0);
    managed_claims(ctx0, ctx1, 0, 1, ndev);
    host_claims(ctx0, ctx1, ndev);
    free_claims(ctx0, s, pool);
    free_host_claims(ctx0);
    info_claims(ctx0);
    host_out_of_memory(ctx0);
    return 0;
}
