/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * devices.c — list the GPUs libmc sees, as cuDeviceGetCount and friends do.
 * No context is needed: mc_driver_init opens the driver once for the process.
 */
#include <mc/mc.h>

#include <stdio.h>

#define CHECK(call)                                                                                \
    do {                                                                                           \
        mc_status_t s_ = (call);                                                                   \
        if (s_ != MC_OK) {                                                                         \
            fprintf(stderr, "%s: %s\n", #call, mc_status_name(s_));                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

int main(void) {
    CHECK(mc_driver_init(0));
    int count = 0;
    CHECK(mc_device_get_count(&count));
    printf("%d GPU(s)\n", count);
    for (int i = 0; i < count; i++) {
        char name[256], bus[32];
        size_t bytes = 0;
        CHECK(mc_device_get_name(name, sizeof(name), i));
        CHECK(mc_device_get_pci_bus_id(bus, sizeof(bus), i));
        CHECK(mc_device_get_total_mem(&bytes, i));
        printf("  %d: %s, %s, %zu MiB\n", i, name, bus, bytes >> 20);
    }
    printf("PASS\n");
    return 0;
}
