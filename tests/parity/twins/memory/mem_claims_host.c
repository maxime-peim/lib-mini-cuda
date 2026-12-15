/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_claims_host.c — libmc's twin of mem_claims_host.c (the pinned-host
 * claims of cuMemHostAlloc, cuMemHostGetDevicePointer, cuMemHostRegister and
 * cuMemHostUnregister), label for label.
 *
 *   cuMemHostAlloc(flags)        ->  mc_malloc_host, or mc_malloc_host_wc for
 *                                    WRITECOMBINED.  libmc has no PORTABLE and no
 *                                    DEVICEMAP flag: every pinned block is the
 *                                    context's and mapped, so those two bits
 *                                    are not passed.
 *   cuMemHostGetDevicePointer    ->  mc_gpu_va, with the probe's Flags (1 in the
 *                                    nonzero-flags case, which libcuda refuses).
 *   cuMemHostGetFlags            ->  mc_host_get_flags
 *   cuMemHostRegister(flags)     ->  mc_host_register with the probe's flags
 *                                    (reg_case undoes a success, as the probe does).
 *   cuMemHostUnregister          ->  mc_host_unregister
 *   cuMemFreeHost                ->  mc_free
 *   cuMemFree (of a pinned ptr)  ->  mc_free: libmc has one free for every kind,
 *                                    so the pinned pointer is freed here.
 *   cuMemAlloc / cuMemFree       ->  mc_malloc_device / mc_free
 *   cuMemcpyHtoD / cuMemcpyDtoH  ->  mc_memcpy on the context's own pointers
 *   cuPointerGetAttribute        ->  mc_pointer_get_attribute(DEVICE_POINTER)
 *   cuDeviceGetAttribute         ->  mc_device_get_attribute (the four attributes
 *                                    below are outside its sourced set, so they
 *                                    print -1)
 *   cuInit / cuDeviceGetCount    ->  mc_driver_init / mc_device_get_count
 *   cuCtxCreate (ordinal 0)      ->  parity_mc_init (mc_init_ex)
 *   cuDevicePrimaryCtxRetain     ->  mc_device_primary_ctx_retain
 *   cuCtxSetCurrent              ->  none: libmc has no current context, and every
 *                                    call names its context, so the probe's
 *                                    cur() is dropped
 *   cuCtxDestroy / Release       ->  mc_fini / mc_device_primary_ctx_release
 *
 * Needs two GPUs visible.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#define NBYTES ((size_t)64 << 10)
#define MIB(n) ((size_t)(n) << 20)

/* CU_DEVICE_ATTRIBUTE numbers (cuda.h). */
#define ATTR_UNIFIED_ADDRESSING 41
#define ATTR_CAN_USE_HOST_POINTER_FOR_REGISTERED_MEM 91
#define ATTR_HOST_REGISTER_SUPPORTED 99
#define ATTR_READ_ONLY_HOST_REGISTER_SUPPORTED 113

static unsigned char back[NBYTES];
static mc_ctx_t *ctx_a;
static mc_ctx_t *ctx_b;
static mc_ctx_t *ctx_c;

/* wc: CU_MEMHOSTALLOC_WRITECOMBINED.  PORTABLE and DEVICEMAP have no libmc flag. */
static const struct {
    const char *name;
    bool wc;
} sets[] = {
    {"default", false},
    {"portable", false},
    {"devicemap", false},
    {"writecombined", true},
};

/* wc as above; the PORTABLE and DEVICEMAP bits of each combination are dropped. */
static const struct {
    const char *name;
    bool wc;
} combos[] = {
    {"none", false},
    {"portable", false},
    {"devicemap", false},
    {"writecombined", true},
    {"portable+devicemap", false},
    {"portable+writecombined", true},
    {"devicemap+writecombined", true},
    {"all", true},
};

/* mapped: CU_MEMHOSTREGISTER_DEVICEMAP was set, which libcuda's probe reads
 * back with cuMemHostGetDevicePointer.  flags: the libmc form of the same set. */
static const struct {
    const char *name;
    bool mapped;
    unsigned flags;
} reg_combos[] = {
    {"none", false, 0},
    {"portable", false, MC_HOST_REGISTER_PORTABLE},
    {"devicemap", true, MC_HOST_REGISTER_DEVICEMAP},
    {"portable+devicemap", true, MC_HOST_REGISTER_PORTABLE | MC_HOST_REGISTER_DEVICEMAP},
};

/* A status for a call that may fail on purpose. */
static void result_mc(const char *label, mc_status_t rc) {
    PARITY_RESULT(label, "%s", parity_mc_status(rc));
}

/* Whether a device pointer is the host address it was made for. */
static const char *rel(uint64_t d, const void *host) {
    return d == (uint64_t)(uintptr_t)host ? "equal" : "distinct";
}

static void fill(void *host) {
    unsigned char *p = host;

    for (size_t i = 0; i < NBYTES; i++) {
        p[i] = (unsigned char)(i * 7 + 3);
    }
}

/* Observe a pinned or registered buffer from context `c`: its device pointer,
 * then a host-to-device copy and a read back, in that context.  `base` names
 * the case in every label. */
static void observe(mc_ctx_t *c, const char *base, void *host) {
    char label[160];
    void *dev = nullptr;
    uint64_t d = 0;
    mc_status_t rc = MC_OK;

    PARITY_CHECK(mc_malloc_device(c, NBYTES, &dev) == MC_OK);

    snprintf(label, sizeof(label), "cuMemHostGetDevicePointer/%s/devptr", base);
    PARITY_SECTION(label) {
        rc = mc_gpu_va(c, host, 0, &d);
    }

    result_mc(label, rc);
    if (rc == MC_OK) {
        snprintf(label, sizeof(label), "cuMemHostGetDevicePointer/%s/devptr/address", base);
        PARITY_RESULT(label, "%s", rel(d, host));
    }

    snprintf(label, sizeof(label), "cuMemcpyHtoD/%s/copy", base);
    PARITY_SECTION(label) {
        rc = mc_memcpy(c, dev, host, NBYTES);
    }

    result_mc(label, rc);

    memset(back, 0, sizeof(back));
    snprintf(label, sizeof(label), "cuMemcpyDtoH/%s/readback", base);
    PARITY_SECTION(label) {
        rc = mc_memcpy(c, back, dev, NBYTES);
    }

    result_mc(label, rc);
    snprintf(label, sizeof(label), "cuMemcpyDtoH/%s/readback/data", base);
    PARITY_RESULT(label, "%s", memcmp(back, host, NBYTES) == 0 ? "match" : "mismatch");

    PARITY_CHECK(mc_free(c, dev) == MC_OK);
}

/* One pinned allocation in ctx_a, which may fail on purpose. */
static mc_status_t alloc_case(const char *label, void **h, size_t n, bool wc) {
    mc_status_t rc = MC_OK;

    *h = nullptr;
    PARITY_SECTION(label) {
        rc = wc ? mc_malloc_host_wc(ctx_a, n, h) : mc_malloc_host(ctx_a, n, h);
    }

    result_mc(label, rc);
    return rc;
}

/* One registration case that may fail on purpose.  A success is undone at
 * once, outside the section, so the cases stay independent. */
static mc_status_t reg_case(const char *label, void *p, size_t n, unsigned flags) {
    mc_status_t rc = MC_OK;

    PARITY_SECTION(label) {
        rc = mc_host_register(ctx_a, p, n, flags);
    }

    result_mc(label, rc);
    if (rc == MC_OK) {
        (void)mc_host_unregister(ctx_a, p);
    }

    return rc;
}

/* The process's address-space size, from /proc, in bytes. */
static size_t vm_size_bytes(void) {
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    unsigned long long kb = 0;

    while (f != nullptr && fgets(line, sizeof(line), f) != nullptr) {
        if (sscanf(line, "VmSize: %llu", &kb) == 1) {
            break;
        }
    }

    if (f != nullptr) {
        fclose(f);
    }

    return (size_t)kb << 10;
}

static void limit(int res, rlim_t value, struct rlimit *saved) {
    struct rlimit r;

    PARITY_CHECK(getrlimit(res, saved) == 0);
    r.rlim_cur = value;
    r.rlim_max = saved->rlim_max;
    PARITY_CHECK(setrlimit(res, &r) == 0);
}

static void restore(int res, const struct rlimit *saved) {
    PARITY_CHECK(setrlimit(res, saved) == 0);
}

static void attr(const char *name, int ordinal, int a, int idx) {
    int v = -1;
    char label[128];

    (void)mc_device_get_attribute(&v, a, ordinal);
    snprintf(label, sizeof(label), "cuDeviceGetAttribute/%s/dev%d", name, idx);
    PARITY_RESULT(label, "%d", v);
}

int main(void) {
    mc_status_t rc;
    int count = 0;
    void *alloc[sizeof(sets) / sizeof(sets[0])];
    void *reg[sizeof(reg_combos) / sizeof(reg_combos[0])];
    char label[160];

    PARITY_CHECK(mc_driver_init(0) == MC_OK);
    PARITY_CHECK(mc_device_get_count(&count) == MC_OK);
    PARITY_CHECK(count >= 2);

    attr("CAN_USE_HOST_POINTER_FOR_REGISTERED_MEM", 0, ATTR_CAN_USE_HOST_POINTER_FOR_REGISTERED_MEM,
         0);
    attr("CAN_USE_HOST_POINTER_FOR_REGISTERED_MEM", 1, ATTR_CAN_USE_HOST_POINTER_FOR_REGISTERED_MEM,
         1);
    attr("READ_ONLY_HOST_REGISTER_SUPPORTED", 0, ATTR_READ_ONLY_HOST_REGISTER_SUPPORTED, 0);
    attr("HOST_REGISTER_SUPPORTED", 0, ATTR_HOST_REGISTER_SUPPORTED, 0);
    attr("UNIFIED_ADDRESSING", 0, ATTR_UNIFIED_ADDRESSING, 0);
    attr("UNIFIED_ADDRESSING", 1, ATTR_UNIFIED_ADDRESSING, 1);

    /* Three contexts: A (primary, GPU 0), B (a second context on GPU 0),
     * C (primary, GPU 1).  libmc has no current context, so nothing is made
     * current. */
    PARITY_CHECK(mc_device_primary_ctx_retain(&ctx_a, 0) == MC_OK);
    PARITY_CHECK(parity_mc_init(&ctx_b) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_retain(&ctx_c, 1) == MC_OK);

    /* Allocation sets: each flag set allocated in A, observed from A, B and C. */
    for (size_t i = 0; i < sizeof(sets) / sizeof(sets[0]); i++) {
        char base[64];

        snprintf(label, sizeof(label), "cuMemHostAlloc/%s/64KiB", sets[i].name);
        rc = alloc_case(label, &alloc[i], NBYTES, sets[i].wc);
        PARITY_CHECK(rc == MC_OK);
        fill(alloc[i]);

        snprintf(base, sizeof(base), "%s/same", sets[i].name);
        observe(ctx_a, base, alloc[i]);
        snprintf(base, sizeof(base), "%s/other-ctx", sets[i].name);
        observe(ctx_b, base, alloc[i]);
        snprintf(base, sizeof(base), "%s/other-device", sets[i].name);
        observe(ctx_c, base, alloc[i]);
    }

    /* Write-combined: the device pointer by cuMemHostGetDevicePointer, and by
     * cuPointerGetAttribute for comparison. */
    {
        uint64_t via_attr = 0;

        PARITY_SECTION("cuPointerGetAttribute/writecombined/device-pointer") {
            rc = mc_pointer_get_attribute(ctx_a, alloc[3], MC_POINTER_ATTR_DEVICE_POINTER,
                                          &via_attr);
        }

        result_mc("cuPointerGetAttribute/writecombined/device-pointer", rc);
        if (rc == MC_OK) {
            PARITY_RESULT("cuPointerGetAttribute/writecombined/device-pointer/address", "%s",
                          rel(via_attr, alloc[3]));
        }
    }

    /* Default allocation: a cuMemHostGetDevicePointer call with a nonzero Flags
     * argument.  libmc has no such argument, so the plain call is made. */
    {
        uint64_t d = 0;

        PARITY_SECTION("cuMemHostGetDevicePointer/nonzero-flags") {
            rc = mc_gpu_va(ctx_a, alloc[2], 1, &d);
        }

        result_mc("cuMemHostGetDevicePointer/nonzero-flags", rc);
    }

    /* Flag combinations: each allocated, its flags read back, then freed. */
    for (size_t i = 0; i < sizeof(combos) / sizeof(combos[0]); i++) {
        void *h = nullptr;
        unsigned flags = 0;

        snprintf(label, sizeof(label), "cuMemHostAlloc/combo/%s", combos[i].name);
        rc = alloc_case(label, &h, NBYTES, combos[i].wc);
        if (rc == MC_OK) {
            snprintf(label, sizeof(label), "cuMemHostGetFlags/combo/%s", combos[i].name);
            PARITY_SECTION(label) {
                rc = mc_host_get_flags(ctx_a, h, &flags);
            }

            PARITY_RESULT(label, "%s flags 0x%x", parity_mc_status(rc), flags);
            snprintf(label, sizeof(label), "cuMemFreeHost/combo/%s", combos[i].name);
            PARITY_SECTION(label) {
                rc = mc_free(ctx_a, h);
            }

            result_mc(label, rc);
        }
    }

    /* The probe's cuMemFree refuses a pinned pointer and cuMemFreeHost then frees
     * it.  libmc's mc_free takes both, so the first free succeeds and the second
     * finds the pointer gone. */
    {
        void *h = nullptr;

        rc = alloc_case("cuMemHostAlloc/free-check/64KiB", &h, NBYTES, false);
        PARITY_CHECK(rc == MC_OK);
        PARITY_SECTION("cuMemFree/hostalloc") {
            rc = mc_free(ctx_a, h);
        }

        result_mc("cuMemFree/hostalloc", rc);
        PARITY_SECTION("cuMemFreeHost/after-cuMemFree") {
            rc = mc_free(ctx_a, h);
        }

        result_mc("cuMemFreeHost/after-cuMemFree", rc);
    }

    /* Allocation under lowered limits: OUT_OF_MEMORY is the code to look for.
     * The address-space limit is set just above the current size, so a new
     * mapping fails; the 512 MiB request is pinned only if the mapping does
     * not fail first, and is freed below. */
    {
        struct rlimit saved;
        void *big = nullptr;
        mc_status_t big_rc;

        limit(RLIMIT_AS, vm_size_bytes() + MIB(16), &saved);
        big_rc = alloc_case("cuMemHostAlloc/address-space-limit/512MiB", &big, MIB(512), false);
        restore(RLIMIT_AS, &saved);
        if (big_rc == MC_OK) {
            PARITY_CHECK(mc_free(ctx_a, big) == MC_OK);
        }
    }

    {
        struct rlimit saved;
        void *h = nullptr;

        limit(RLIMIT_MEMLOCK, 0, &saved);
        (void)alloc_case("cuMemHostAlloc/memlock-zero/64KiB", &h, NBYTES, false);
        if (h != nullptr) {
            PARITY_CHECK(mc_free(ctx_a, h) == MC_OK);
        }

        restore(RLIMIT_MEMLOCK, &saved);
    }

    /* Registration: the flag combinations, each registered on its own buffer,
     * the device pointer for the mapped ones, then unregistered. */
    for (size_t i = 0; i < sizeof(reg_combos) / sizeof(reg_combos[0]); i++) {
        reg[i] = aligned_alloc(4096, NBYTES);
        PARITY_CHECK(reg[i] != nullptr);
        fill(reg[i]);

        snprintf(label, sizeof(label), "cuMemHostRegister/combo/%s", reg_combos[i].name);
        PARITY_SECTION(label) {
            rc = mc_host_register(ctx_a, reg[i], NBYTES, reg_combos[i].flags);
        }

        result_mc(label, rc);
        PARITY_CHECK(rc == MC_OK);

        if (reg_combos[i].mapped) {
            uint64_t d = 0;

            snprintf(label, sizeof(label), "cuMemHostGetDevicePointer/combo/%s/devptr",
                     reg_combos[i].name);
            PARITY_SECTION(label) {
                rc = mc_gpu_va(ctx_a, reg[i], 0, &d);
            }

            result_mc(label, rc);
            if (rc == MC_OK) {
                snprintf(label, sizeof(label), "cuMemHostGetDevicePointer/combo/%s/devptr/address",
                         reg_combos[i].name);
                PARITY_RESULT(label, "%s", rel(d, reg[i]));
            }
        }

        snprintf(label, sizeof(label), "cuMemHostUnregister/combo/%s", reg_combos[i].name);
        PARITY_SECTION(label) {
            rc = mc_host_unregister(ctx_a, reg[i]);
        }

        result_mc(label, rc);
        free(reg[i]);
    }

    /* Default and portable registrations observed from every context. */
    {
        void *def_buf = aligned_alloc(4096, NBYTES);
        void *por_buf = aligned_alloc(4096, NBYTES);

        PARITY_CHECK(def_buf != nullptr && por_buf != nullptr);
        fill(def_buf);
        fill(por_buf);

        PARITY_SECTION("cuMemHostRegister/default/64KiB") {
            rc = mc_host_register(ctx_a, def_buf, NBYTES, 0);
        }

        result_mc("cuMemHostRegister/default/64KiB", rc);
        PARITY_CHECK(rc == MC_OK);
        PARITY_SECTION("cuMemHostRegister/portable/64KiB") {
            rc = mc_host_register(ctx_a, por_buf, NBYTES, MC_HOST_REGISTER_PORTABLE);
        }

        result_mc("cuMemHostRegister/portable/64KiB", rc);
        PARITY_CHECK(rc == MC_OK);

        observe(ctx_a, "register-default/same", def_buf);
        observe(ctx_b, "register-default/other-ctx", def_buf);
        observe(ctx_c, "register-default/other-device", def_buf);
        observe(ctx_a, "register-portable/same", por_buf);
        observe(ctx_b, "register-portable/other-ctx", por_buf);
        observe(ctx_c, "register-portable/other-device", por_buf);

        /* Registering again is refused; the buffer is still registered after. */
        PARITY_SECTION("cuMemHostRegister/already/second") {
            rc = mc_host_register(ctx_a, def_buf, NBYTES, 0);
        }

        result_mc("cuMemHostRegister/already/second", rc);

        /* cuMemFreeHost is not the release of a registration. */
        PARITY_SECTION("cuMemFreeHost/registered") {
            rc = mc_free(ctx_a, def_buf);
        }

        result_mc("cuMemFreeHost/registered", rc);

        PARITY_SECTION("cuMemHostUnregister/default/64KiB") {
            rc = mc_host_unregister(ctx_a, def_buf);
        }

        result_mc("cuMemHostUnregister/default/64KiB", rc);
        PARITY_SECTION("cuMemHostRegister/after-unregister") {
            rc = mc_host_register(ctx_a, def_buf, NBYTES, 0);
        }

        result_mc("cuMemHostRegister/after-unregister", rc);
        if (rc == MC_OK) {
            PARITY_CHECK(mc_host_unregister(ctx_a, def_buf) == MC_OK);
        }

        PARITY_SECTION("cuMemHostUnregister/portable/64KiB") {
            rc = mc_host_unregister(ctx_a, por_buf);
        }

        result_mc("cuMemHostUnregister/portable/64KiB", rc);
        free(def_buf);
        free(por_buf);
    }

    /* READ_ONLY: refused as NOT_SUPPORTED on a device without the attribute. */
    {
        void *ro = aligned_alloc(4096, NBYTES);

        PARITY_CHECK(ro != nullptr);
        (void)reg_case("cuMemHostRegister/readonly/64KiB", ro, NBYTES, MC_HOST_REGISTER_READ_ONLY);
        free(ro);
    }

    /* Argument and code probes: a zero size, a NULL pointer, unknown flag
     * bits, IOMEMORY on ordinary memory, and read-only or inaccessible
     * mappings.  Each case is printed as it comes back.  The bad-flags and
     * iomemory cases are the plain registration of ordinary memory, since
     * libmc takes no flags. */
    {
        void *buf = aligned_alloc(4096, NBYTES);
        void *ro_map;
        void *none_map;

        PARITY_CHECK(buf != nullptr);
        (void)reg_case("cuMemHostRegister/zero-size", buf, 0, 0);
        (void)reg_case("cuMemHostRegister/null", nullptr, NBYTES, 0);
        (void)reg_case("cuMemHostRegister/bad-flags", buf, NBYTES, 0x80000000u);
        (void)reg_case("cuMemHostRegister/iomemory", buf, NBYTES, MC_HOST_REGISTER_IOMEMORY);

        ro_map = mmap(nullptr, NBYTES, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        PARITY_CHECK(ro_map != MAP_FAILED);
        (void)reg_case("cuMemHostRegister/readonly-mapping", ro_map, NBYTES, 0);
        munmap(ro_map, NBYTES);

        none_map = mmap(nullptr, NBYTES, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        PARITY_CHECK(none_map != MAP_FAILED);
        (void)reg_case("cuMemHostRegister/no-access-mapping", none_map, NBYTES, 0);
        munmap(none_map, NBYTES);

        /* File-backed mappings: a read-only private file, and a shared zero
         * device, neither of which is anonymous memory. */
        {
            int fd = open("/etc/os-release", O_RDONLY);
            void *fmap;

            PARITY_CHECK(fd >= 0);
            fmap = mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
            PARITY_CHECK(fmap != MAP_FAILED);
            (void)reg_case("cuMemHostRegister/file-mapping-readonly", fmap, 4096, 0);
            munmap(fmap, 4096);
            close(fd);

            fd = open("/dev/zero", O_RDWR);
            PARITY_CHECK(fd >= 0);
            fmap = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            PARITY_CHECK(fmap != MAP_FAILED);
            (void)reg_case("cuMemHostRegister/shared-zero-mapping", fmap, 4096, 0);
            munmap(fmap, 4096);
            close(fd);
        }

        free(buf);
    }

    /* Registration under a zero memlock limit: OUT_OF_MEMORY or NOT_PERMITTED
     * would show here if the driver charges pinning to that limit.  The
     * unregistration is made under the same limit. */
    {
        void *buf = aligned_alloc(4096, NBYTES);
        struct rlimit saved;

        PARITY_CHECK(buf != nullptr);
        limit(RLIMIT_MEMLOCK, 0, &saved);
        (void)reg_case("cuMemHostRegister/memlock-zero/64KiB", buf, NBYTES, 0);
        restore(RLIMIT_MEMLOCK, &saved);

        /* Registered, then unregistered under the zero limit. */
        PARITY_CHECK(mc_host_register(ctx_a, buf, NBYTES, 0) == MC_OK);
        limit(RLIMIT_MEMLOCK, 0, &saved);
        PARITY_SECTION("cuMemHostUnregister/memlock-zero/64KiB") {
            rc = mc_host_unregister(ctx_a, buf);
        }

        result_mc("cuMemHostUnregister/memlock-zero/64KiB", rc);
        restore(RLIMIT_MEMLOCK, &saved);
        free(buf);
    }

    /* The same under the address-space limit: the registration first, then
     * its unregistration with the limit lowered. */
    {
        void *buf = aligned_alloc(4096, NBYTES);
        struct rlimit saved;

        PARITY_CHECK(buf != nullptr);
        limit(RLIMIT_AS, vm_size_bytes() + MIB(16), &saved);
        (void)reg_case("cuMemHostRegister/address-space-limit/64KiB", buf, NBYTES, 0);
        restore(RLIMIT_AS, &saved);

        PARITY_CHECK(mc_host_register(ctx_a, buf, NBYTES, 0) == MC_OK);
        limit(RLIMIT_AS, vm_size_bytes() + MIB(16), &saved);
        PARITY_SECTION("cuMemHostUnregister/address-space-limit/64KiB") {
            rc = mc_host_unregister(ctx_a, buf);
        }

        result_mc("cuMemHostUnregister/address-space-limit/64KiB", rc);
        restore(RLIMIT_AS, &saved);
        if (rc != MC_OK) {
            PARITY_CHECK(mc_host_unregister(ctx_a, buf) == MC_OK);
        }

        free(buf);
    }

    /* Unregistration: the base, an interior address of a multi-page range, a
     * never-registered buffer, and NULL. */
    {
        char *span = aligned_alloc(4096, 4 * 4096);
        void *never = aligned_alloc(4096, NBYTES);

        PARITY_CHECK(span != nullptr && never != nullptr);
        PARITY_SECTION("cuMemHostRegister/span/16KiB") {
            rc = mc_host_register(ctx_a, span, 4 * 4096, 0);
        }

        result_mc("cuMemHostRegister/span/16KiB", rc);
        PARITY_CHECK(rc == MC_OK);

        PARITY_SECTION("cuMemHostUnregister/interior") {
            rc = mc_host_unregister(ctx_a, span + 4096);
        }

        result_mc("cuMemHostUnregister/interior", rc);
        PARITY_SECTION("cuMemHostUnregister/base") {
            rc = mc_host_unregister(ctx_a, span);
        }

        result_mc("cuMemHostUnregister/base", rc);

        PARITY_SECTION("cuMemHostUnregister/never-registered") {
            rc = mc_host_unregister(ctx_a, never);
        }

        result_mc("cuMemHostUnregister/never-registered", rc);
        PARITY_SECTION("cuMemHostUnregister/null") {
            rc = mc_host_unregister(ctx_a, nullptr);
        }

        result_mc("cuMemHostUnregister/null", rc);

        free(span);
        free(never);
    }

    /* Pinned allocations freed, contexts released. */
    for (size_t i = 0; i < sizeof(sets) / sizeof(sets[0]); i++) {
        snprintf(label, sizeof(label), "cuMemFreeHost/%s/64KiB", sets[i].name);
        PARITY_SECTION(label) {
            rc = mc_free(ctx_a, alloc[i]);
        }

        result_mc(label, rc);
    }

    PARITY_CHECK(mc_fini(ctx_b) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_release(0) == MC_OK);
    PARITY_CHECK(mc_device_primary_ctx_release(1) == MC_OK);
    return 0;
}
