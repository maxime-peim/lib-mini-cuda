/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mem_pointer.mc.c — libmc's twin of mem_pointer.c: the same sections, made
 * with libmc's nearest calls, so `parity diff memory/mem_pointer` compares
 * them.
 *
 *   cuPointerGetAttribute(s)  ->  mc_pointer_get_attribute(s)
 *   cuMemAlloc                ->  mc_malloc_device(ctx, n)
 *   cuMemAllocHost            ->  mc_malloc_host(ctx, n)
 *   cuMemHostRegister         ->  mc_host_register(ctx, p, n, 0)
 *   cuMemAllocManaged         ->  mc_malloc_managed(ctx, n)
 *
 * Every attribute is asked, by its CUDA number.
 *   cuPointerSetAttribute     ->  mc_pointer_set_attribute
 * The batches ask libcuda's list, in its order.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KIB(n) ((size_t)(n) << 10)
#define MIB(n) ((size_t)(n) << 20)

/* Every attribute in cuda.h, by its CU_POINTER_ATTRIBUTE_* number. */
static const struct {
    const char *name;
    int attr;
} attrs[] = {
    {"context", 1},
    {"memory-type", MC_POINTER_ATTR_MEMORY_TYPE},
    {"device-pointer", MC_POINTER_ATTR_DEVICE_POINTER},
    {"host-pointer", MC_POINTER_ATTR_HOST_POINTER},
    {"p2p-tokens", MC_POINTER_ATTR_P2P_TOKENS},
    {"sync-memops", 6},
    {"buffer-id", 7},
    {"is-managed", MC_POINTER_ATTR_IS_MANAGED},
    {"device-ordinal", MC_POINTER_ATTR_DEVICE_ORDINAL},
    {"legacy-ipc-capable", 10},
    {"range-start", MC_POINTER_ATTR_RANGE_START},
    {"range-size", MC_POINTER_ATTR_RANGE_SIZE},
    {"mapped", MC_POINTER_ATTR_MAPPED},
    {"allowed-handle-types", 14},
    {"gpudirect-rdma-capable", MC_POINTER_ATTR_GPUDIRECT_RDMA_CAPABLE},
    {"access-flags", MC_POINTER_ATTR_ACCESS_FLAGS},
    {"mempool-handle", 17},
    {"mapping-size", MC_POINTER_ATTR_MAPPING_SIZE},
    {"mapping-base", MC_POINTER_ATTR_MAPPING_BASE},
    {"memory-block-id", 20},
    {"hw-decompress-capable", 21},
};

#define NATTRS (sizeof(attrs) / sizeof(attrs[0]))

/* libcuda's batch: every attribute but host-pointer and p2p-tokens. */
static const mc_pointer_attr_t batch_attrs[] = {
    MC_POINTER_ATTR_CONTEXT,
    MC_POINTER_ATTR_MEMORY_TYPE,
    MC_POINTER_ATTR_DEVICE_POINTER,
    MC_POINTER_ATTR_SYNC_MEMOPS,
    MC_POINTER_ATTR_BUFFER_ID,
    MC_POINTER_ATTR_IS_MANAGED,
    MC_POINTER_ATTR_DEVICE_ORDINAL,
    MC_POINTER_ATTR_IS_LEGACY_IPC_CAPABLE,
    MC_POINTER_ATTR_RANGE_START,
    MC_POINTER_ATTR_RANGE_SIZE,
    MC_POINTER_ATTR_MAPPED,
    MC_POINTER_ATTR_ALLOWED_HANDLE_TYPES,
    MC_POINTER_ATTR_GPUDIRECT_RDMA_CAPABLE,
    MC_POINTER_ATTR_ACCESS_FLAGS,
    MC_POINTER_ATTR_MEMPOOL_HANDLE,
    MC_POINTER_ATTR_MAPPING_SIZE,
    MC_POINTER_ATTR_MAPPING_BASE,
    MC_POINTER_ATTR_MEMORY_BLOCK_ID,
    MC_POINTER_ATTR_HW_DECOMPRESS_CAPABLE,
};

#define NBATCH (sizeof(batch_attrs) / sizeof(batch_attrs[0]))

static unsigned char result[NATTRS][64];
static void *batch_data[NBATCH];
static mc_ctx_t *ctx;

/* Addresses, handles and tokens differ between two allocators by nature, so
 * their values print free-form; the rest are compared.  Takes libcuda's
 * attribute numbers, which MC_POINTER_ATTR_* shares. */
static bool by_nature(int a) {
    switch (a) {
    case 1:  /* context */
    case 3:  /* device-pointer */
    case 4:  /* host-pointer */
    case 5:  /* p2p-tokens */
    case 7:  /* buffer-id */
    case 11: /* range-start */
    case 17: /* mempool-handle */
    case 19: /* mapping-base */
    case 20: /* memory-block-id */
        return true;
    default:
        return false;
    }
}

static const char *name_of(int a) {
    for (size_t i = 0; i < NATTRS; i++) {
        if (attrs[i].attr == a) {
            return attrs[i].name;
        }
    }

    return "?";
}

static void print_value(const char *label, int a, const void *slot) {
    const unsigned long long *w = slot;

    if (by_nature(a)) {
        printf("%s -> value 0x%llx 0x%llx\n", label, w[0], w[1]);
    } else {
        PARITY_RESULT(label, "value 0x%llx 0x%llx", w[0], w[1]);
    }
}

/* A batch's status, then each attribute's answer under `label/<name>`. */
static void print_batch(const char *label, mc_status_t rc) {
    char sub[160];

    PARITY_RESULT(label, "%s", parity_mc_status(rc));
    for (size_t i = 0; i < NBATCH; i++) {
        snprintf(sub, sizeof(sub), "%s/%s", label, name_of((int)batch_attrs[i]));
        print_value(sub, (int)batch_attrs[i], batch_data[i]);
    }
}

/* Poison the slots, query the batch at `ptr` under `label`, and print it. */
static void batch(const char *label, const void *ptr) {
    mc_status_t rc;

    for (size_t i = 0; i < NBATCH; i++) {
        batch_data[i] = result[i];
    }

    memset(result, 0xa5, sizeof(result));
    PARITY_SECTION(label) {
        rc = mc_pointer_get_attributes(ctx, ptr, (unsigned)NBATCH, batch_attrs, batch_data);
    }

    print_batch(label, rc);
}

int main(void) {
    char label[96];
    mc_status_t rc;
    uint32_t memtype = 0;

    PARITY_CHECK(parity_mc_init(&ctx) == MC_OK);

    void *dev_ptr = nullptr;
    PARITY_CHECK(mc_malloc_device(ctx, MIB(2), &dev_ptr) == MC_OK);
    void *host_ptr = nullptr;
    PARITY_CHECK(mc_malloc_host(ctx, KIB(64), &host_ptr) == MC_OK);
    void *managed_ptr = nullptr;
    PARITY_CHECK(mc_malloc_managed(ctx, MIB(2), &managed_ptr) == MC_OK);
    char *registered = aligned_alloc(KIB(64), KIB(64));
    PARITY_CHECK(dev_ptr != nullptr && host_ptr != nullptr && managed_ptr != nullptr &&
                 registered != nullptr);
    PARITY_CHECK(mc_host_register(ctx, registered, KIB(64), 0) == MC_OK);
    void *odd_dev = nullptr;
    PARITY_CHECK(mc_malloc_device(ctx, 1000, &odd_dev) == MC_OK);
    void *odd_host = nullptr;
    rc = mc_malloc_host(ctx, 1000, &odd_host);
    char *odd_page = aligned_alloc(KIB(4), KIB(4));
    PARITY_CHECK(odd_dev != nullptr && odd_host != nullptr && odd_page != nullptr);
    PARITY_CHECK(mc_host_register(ctx, odd_page + 100, 1000, 0) == MC_OK);

    const struct {
        const char *name;
        const void *ptr;
    } kinds[] = {
        {"device", (char *)dev_ptr + 100},
        {"host", (char *)host_ptr + 100},
        {"registered", registered + 100},
        {"managed", (char *)managed_ptr + 100},
        {"device-1000B", (char *)odd_dev + 100},
        {"device-1000B-past-end", (char *)odd_dev + 1000},
        {"host-1000B", (char *)odd_host + 100},
        {"registered-1000B", odd_page + 200},
        {"unknown", (void *)0x1000},
    };

    for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
        for (size_t i = 0; i < NATTRS; i++) {
            snprintf(label, sizeof(label), "cuPointerGetAttribute/%s/%s", attrs[i].name,
                     kinds[k].name);
            memset(result[i], 0xa5, sizeof(result[i]));
            PARITY_SECTION(label) {
                rc = mc_pointer_get_attribute(ctx, kinds[k].ptr, (mc_pointer_attr_t)attrs[i].attr,
                                              result[i]);
            }

            PARITY_RESULT(label, "%s", parity_mc_status(rc));
            print_value(label, attrs[i].attr, result[i]);
        }
    }

    batch("cuPointerGetAttributes/device/first", (char *)dev_ptr + 100);
    batch("cuPointerGetAttributes/device/second", (char *)dev_ptr + 100);
    PARITY_SECTION("cuPointerGetAttribute/memory-type/host") {
        rc = mc_pointer_get_attribute(ctx, host_ptr, MC_POINTER_ATTR_MEMORY_TYPE, &memtype);
    }

    PARITY_RESULT("cuPointerGetAttribute/memory-type/host", "%s type %u", parity_mc_status(rc),
                  memtype);
    PARITY_SECTION("cuPointerGetAttribute/memory-type/managed") {
        rc = mc_pointer_get_attribute(ctx, managed_ptr, MC_POINTER_ATTR_MEMORY_TYPE, &memtype);
    }

    PARITY_RESULT("cuPointerGetAttribute/memory-type/managed", "%s type %u", parity_mc_status(rc),
                  memtype);
    batch("cuPointerGetAttributes/managed/all", managed_ptr);
    batch("cuPointerGetAttributes/host/all", host_ptr);
    batch("cuPointerGetAttributes/unknown/all", (void *)0x1000);

    static const struct {
        const char *name;
        mc_pointer_attr_t attr;
    } odd_ones[] = {
        {"host-pointer", MC_POINTER_ATTR_HOST_POINTER},
        {"p2p-tokens", MC_POINTER_ATTR_P2P_TOKENS},
    };

    for (size_t o = 0; o < 2; o++) {
        for (int w = 0; w < 2; w++) {
            mc_pointer_attr_t two[2] = {MC_POINTER_ATTR_MEMORY_TYPE, odd_ones[o].attr};
            void *slots[2] = {result[0], result[1]};
            const void *at = w == 0 ? (const void *)((char *)dev_ptr + 100) : (const void *)0x1000;

            memset(result, 0xa5, sizeof(result));
            snprintf(label, sizeof(label), "cuPointerGetAttributes/%s/%s", odd_ones[o].name,
                     w == 0 ? "device" : "unknown");
            PARITY_SECTION(label) {
                rc = mc_pointer_get_attributes(ctx, at, 2, two, slots);
            }

            PARITY_RESULT(label, "%s", parity_mc_status(rc));
            print_value(label, MC_POINTER_ATTR_MEMORY_TYPE, result[0]);
            print_value(label, (int)odd_ones[o].attr, result[1]);
        }
    }

    {
        uint32_t sync = 1;

        PARITY_SECTION("cuPointerSetAttribute/sync-memops") {
            rc = mc_pointer_set_attribute(ctx, dev_ptr, MC_POINTER_ATTR_SYNC_MEMOPS, &sync);
        }

        PARITY_RESULT("cuPointerSetAttribute/sync-memops", "%s", parity_mc_status(rc));
        PARITY_SECTION("cuPointerGetAttribute/sync-memops/after-set") {
            rc = mc_pointer_get_attribute(ctx, dev_ptr, MC_POINTER_ATTR_SYNC_MEMOPS, &sync);
        }

        PARITY_RESULT("cuPointerGetAttribute/sync-memops/after-set", "%s value %u",
                      parity_mc_status(rc), sync);
    }

    PARITY_CHECK(mc_host_unregister(ctx, odd_page + 100) == MC_OK);
    free(odd_page);
    PARITY_CHECK(mc_free(ctx, odd_host) == MC_OK);
    PARITY_CHECK(mc_free(ctx, odd_dev) == MC_OK);
    PARITY_CHECK(mc_host_unregister(ctx, registered) == MC_OK);
    free(registered);
    PARITY_SECTION("cuMemFreeHost/64KiB/pointer-probe") {
        PARITY_CHECK(mc_free(ctx, host_ptr) == MC_OK);
    }

    PARITY_SECTION("cuMemFree/managed/pointer-probe") {
        PARITY_CHECK(mc_free(ctx, managed_ptr) == MC_OK);
    }

    PARITY_SECTION("cuMemFree/device/pointer-probe") {
        PARITY_CHECK(mc_free(ctx, dev_ptr) == MC_OK);
    }

    PARITY_CHECK(mc_fini(ctx) == MC_OK);
    return 0;
}
