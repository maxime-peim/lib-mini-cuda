/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * device_query.mc.c — libmc's twin of device_query.c.
 *
 *   cuInit/first, cuInit/second                ->  mc_driver_init (twice)
 *   cuDeviceGetCount/first, /second            ->  mc_device_get_count
 *   cuDeviceGetName/first, /second             ->  mc_device_get_name
 *   cuDeviceTotalMem/first                     ->  mc_device_get_total_mem
 *   cuDeviceGetAttribute/MULTIPROCESSOR_COUNT  ->  mc_device_get_attribute(16)
 *   cuDeviceComputeCapability/first            ->  mc_device_get_attribute(75), (76)
 *   cuDeviceGetUuid/first                      ->  mc_device_get_uuid
 *   cuDeviceGetPCIBusId/first                  ->  mc_device_get_pci_bus_id
 *   cuDevicePrimaryCtxGetState (3 sections)    ->  mc_device_primary_ctx_get_state
 *   cuDevicePrimaryCtxRetain/first, /second    ->  mc_device_primary_ctx_retain
 *   cuDevicePrimaryCtxRelease/first, /last     ->  mc_device_primary_ctx_release
 *
 *   cuDeviceGet/0                              ->  none: libmc takes an ordinal (empty)
 *   cuDriverGetVersion/first                   ->  none (empty)
 *   cuDeviceGetAttribute/MAX_THREADS_PER_BLOCK ->  mc_device_get_attribute(1): MC_EUNSUPPORTED
 *   cuDeviceGetProperties/first                ->  none: five opaque controls (empty)
 *
 * The empty sections run so their labels appear; the card entries name them as gaps.
 */

#include "parity.h"
#include "parity_mc.h"

#include <mc/mc.h>

#include <stdio.h>

/* CU_DEVICE_ATTRIBUTE numbers (cuda.h). */
#define ATTR_MAX_THREADS_PER_BLOCK 1
#define ATTR_MULTIPROCESSOR_COUNT 16
#define ATTR_COMPUTE_CAPABILITY_MAJOR 75
#define ATTR_COMPUTE_CAPABILITY_MINOR 76

int main(void) {
    mc_ctx_t *primary = nullptr;
    mc_status_t rc = MC_OK;
    unsigned state = 0;
    int active = 0;
    int count = 0;
    int value = 0;
    int major = 0;
    int minor = 0;
    char name[128];
    char uuid_text[64];
    unsigned char uuid[16];
    size_t bytes = 0;

    PARITY_SECTION("cuInit/first") {
        PARITY_CHECK(mc_driver_init(0) == MC_OK);
    }

    PARITY_SECTION("cuInit/second") {
        PARITY_CHECK(mc_driver_init(0) == MC_OK);
    }

    PARITY_SECTION("cuDriverGetVersion/first") {
        /* libmc has no driver version query. */
    }

    PARITY_SECTION("cuDeviceGetCount/first") {
        PARITY_CHECK(mc_device_get_count(&count) == MC_OK);
    }

    PARITY_SECTION("cuDeviceGetCount/second") {
        PARITY_CHECK(mc_device_get_count(&count) == MC_OK);
    }

    printf("cuDeviceGetCount -> %d\n", count);

    PARITY_SECTION("cuDeviceGet/0") {
        /* libmc takes the ordinal in each call: no lookup. */
    }

    PARITY_SECTION("cuDeviceGetName/first") {
        PARITY_CHECK(mc_device_get_name(name, sizeof(name), 0) == MC_OK);
    }

    PARITY_SECTION("cuDeviceGetName/second") {
        PARITY_CHECK(mc_device_get_name(name, sizeof(name), 0) == MC_OK);
    }

    printf("cuDeviceGetName -> %s\n", name);

    PARITY_SECTION("cuDeviceTotalMem/first") {
        PARITY_CHECK(mc_device_get_total_mem(&bytes, 0) == MC_OK);
    }

    printf("cuDeviceTotalMem -> %zu\n", bytes);

    PARITY_SECTION("cuDeviceGetAttribute/MAX_THREADS_PER_BLOCK/first") {
        rc = mc_device_get_attribute(&value, ATTR_MAX_THREADS_PER_BLOCK, 0);
    }

    PARITY_RESULT("cuDeviceGetAttribute/MAX_THREADS_PER_BLOCK", "%s", parity_mc_status(rc));

    PARITY_SECTION("cuDeviceGetAttribute/MAX_THREADS_PER_BLOCK/second") {
        (void)mc_device_get_attribute(&value, ATTR_MAX_THREADS_PER_BLOCK, 0);
    }

    PARITY_SECTION("cuDeviceGetAttribute/MULTIPROCESSOR_COUNT/first") {
        PARITY_CHECK(mc_device_get_attribute(&value, ATTR_MULTIPROCESSOR_COUNT, 0) == MC_OK);
    }

    printf("cuDeviceGetAttribute/MULTIPROCESSOR_COUNT -> %d\n", value);

    PARITY_SECTION("cuDeviceComputeCapability/first") {
        PARITY_CHECK(mc_device_get_attribute(&major, ATTR_COMPUTE_CAPABILITY_MAJOR, 0) == MC_OK);
        PARITY_CHECK(mc_device_get_attribute(&minor, ATTR_COMPUTE_CAPABILITY_MINOR, 0) == MC_OK);
    }

    printf("cuDeviceComputeCapability -> %d.%d\n", major, minor);

    PARITY_SECTION("cuDeviceGetProperties/first") {
        /* libmc has no device properties query (the opaque controls are not sourced). */
    }

    PARITY_SECTION("cuDeviceGetUuid/first") {
        PARITY_CHECK(mc_device_get_uuid(uuid, 0) == MC_OK);
    }

    for (int i = 0; i < 16; i++) {
        snprintf(uuid_text + 2 * i, 3, "%02x", uuid[i]);
    }

    printf("cuDeviceGetUuid -> %s\n", uuid_text);

    PARITY_SECTION("cuDeviceGetPCIBusId/first") {
        PARITY_CHECK(mc_device_get_pci_bus_id(name, sizeof(name), 0) == MC_OK);
    }

    printf("cuDeviceGetPCIBusId -> %s\n", name);

    PARITY_SECTION("cuDevicePrimaryCtxGetState/before") {
        PARITY_CHECK(mc_device_primary_ctx_get_state(0, &state, &active) == MC_OK);
    }

    printf("cuDevicePrimaryCtxGetState/before -> flags %u active %d\n", state, active);

    PARITY_SECTION("cuDevicePrimaryCtxRetain/first") {
        PARITY_CHECK(mc_device_primary_ctx_retain(&primary, 0) == MC_OK);
    }

    PARITY_SECTION("cuDevicePrimaryCtxRetain/second") {
        mc_ctx_t *again = nullptr;
        PARITY_CHECK(mc_device_primary_ctx_retain(&again, 0) == MC_OK);
        PARITY_CHECK(again == primary);
    }

    PARITY_SECTION("cuDevicePrimaryCtxGetState/after") {
        PARITY_CHECK(mc_device_primary_ctx_get_state(0, &state, &active) == MC_OK);
    }

    printf("cuDevicePrimaryCtxGetState/after -> flags %u active %d\n", state, active);

    PARITY_SECTION("cuDevicePrimaryCtxRelease/first") {
        PARITY_CHECK(mc_device_primary_ctx_release(0) == MC_OK);
    }

    PARITY_SECTION("cuDevicePrimaryCtxRelease/last") {
        PARITY_CHECK(mc_device_primary_ctx_release(0) == MC_OK);
    }

    PARITY_SECTION("cuDevicePrimaryCtxGetState/released") {
        PARITY_CHECK(mc_device_primary_ctx_get_state(0, &state, &active) == MC_OK);
    }

    printf("cuDevicePrimaryCtxGetState/released -> flags %u active %d\n", state, active);

    return 0;
}
