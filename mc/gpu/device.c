/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/device.c — the public mc_device_get_* queries.  They answer from the
 * device table init.c leaves behind; name and total memory make the one RM
 * control libcuda makes for each.  Every query holds the state lock across its
 * reads and its RM call (gpu/gpu.h).
 */

#include "driver/rm.h"
#include "gpu/device_table.h"
#include "gpu/init.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <nvstatus.h>

#include <stdio.h>
#include <string.h>

/* "0000:5E:00.0" and its terminating NUL, as cuDeviceGetPCIBusId writes it. */
#define MC_PCI_BUS_ID_LEN 13

mc_status_t mc_device_get_count(int *count) {
    mc_status_t out;

    if (count == nullptr) {
        return MC_EINVAL;
    }

    mc__state_lock();
    out = mc__gpu_count(count);
    mc__state_unlock();
    return out;
}

mc_status_t mc_device_get_pci_bus_id(char *buf, int len, int ordinal) {
    mc_gpu_t gpu;
    mc_status_t out;

    if (buf == nullptr || len < MC_PCI_BUS_ID_LEN) {
        return MC_EINVAL;
    }

    mc__state_lock();
    out = mc__gpu_lookup(ordinal, &gpu);
    if (out == MC_OK) {
        snprintf(buf, (size_t)len, "%04X:%02X:%02X.%X", gpu.info->pci_domain, gpu.info->pci_bus,
                 gpu.info->pci_device, gpu.info->pci_function);
    }

    mc__state_unlock();
    return out;
}

mc_status_t mc_device_get_uuid(unsigned char uuid[16], int ordinal) {
    mc_gpu_t gpu;
    mc_status_t out;

    if (uuid == nullptr) {
        return MC_EINVAL;
    }

    mc__state_lock();
    out = mc__gpu_lookup(ordinal, &gpu);
    if (out == MC_OK) {
        memcpy(uuid, gpu.info->uuid, 16);
    }

    mc__state_unlock();
    return out;
}

/* One RM call per name query, as libcuda makes it; the table keeps the name
 * from init for the attribute queries. */
mc_status_t mc_device_get_name(char *name, int len, int ordinal) {
    mc_gpu_t gpu;
    mc_status_t out;
    char fresh[64];

    if (name == nullptr || len < 1) {
        return MC_EINVAL;
    }

    mc__state_lock();
    out = mc__gpu_lookup(ordinal, &gpu);
    if (out == MC_OK) {
        out = mc__gpu_status(mc__gpu_name(gpu.h_subdevice, fresh));
        if (out == MC_OK) {
            snprintf(name, (size_t)len, "%s", fresh);
        }
    }

    mc__state_unlock();
    return out;
}

/* libcuda's cuDeviceTotalMem makes one client control (MEMACCT_GET_IMPL); the
 * value is the heap size read at init. */
mc_status_t mc_device_get_total_mem(size_t *bytes, int ordinal) {
    mc_gpu_t gpu;
    mc_status_t out;
    NvU32 impl = 0;

    if (bytes == nullptr) {
        return MC_EINVAL;
    }

    mc__state_lock();
    out = mc__gpu_lookup(ordinal, &gpu);
    if (out == MC_OK) {
        out = mc__gpu_status(mc__rm_memacct_impl(gpu.ctl_fd, gpu.client, &impl));
        if (out == MC_OK) {
            *bytes = (size_t)gpu.info->total_mem;
        }
    }

    mc__state_unlock();
    return out;
}

mc_status_t mc_device_get_attribute(int *value, int attr, int ordinal) {
    mc_gpu_t gpu;
    mc_status_t out;

    if (value == nullptr) {
        return MC_EINVAL;
    }

    mc__state_lock();
    out = mc__gpu_lookup(ordinal, &gpu);
    if (out == MC_OK) {
        out = mc__device_attribute(gpu.info, attr, value);
    }

    mc__state_unlock();
    return out;
}
