/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/device_table.c — CUDA ordinal assignment and the device attributes
 * answered from mc_dev_info_t.  Pure: no driver calls, so the unit tests run
 * without a GPU.
 */

#include "gpu/device_table.h"

#include <stdlib.h>
#include <string.h>

/* Whether the token's hex digits, ignoring case and dashes, start `uuid`. */
static bool uuid_starts_with(const char *tok, const char *end, const uint8_t uuid[16]) {
    static const char hex[] = "0123456789abcdef";
    int digit = 0;

    for (const char *t = tok; t < end; t++) {
        int c = *t >= 'A' && *t <= 'F' ? *t - 'A' + 'a' : *t;

        if (c == '-') {
            continue;
        }

        if (digit == 32 ||
            c != hex[digit % 2 == 0 ? uuid[digit / 2] >> 4 : uuid[digit / 2] & 0xf]) {
            return false;
        }

        digit++;
    }

    return digit > 0;
}

/* The GPU whose UUID the token after "GPU-" starts; -1 for none or several. */
static int by_uuid(const char *tok, const char *end, const uint8_t (*uuids)[16], int n) {
    int found = -1;

    for (int g = 0; g < n; g++) {
        if (!uuid_starts_with(tok, end, uuids[g])) {
            continue;
        }

        if (found >= 0) {
            return -1;
        }

        found = g;
    }

    return found;
}

/* The PCI index of the GPU the UUID token names; -1 for none. */
static int uuid_pci_index(const char *tok, const char *end, const int *pci_to_probe,
                          const uint8_t (*uuids)[16], int n) {
    int g = by_uuid(tok, end, uuids, n);

    for (int i = 0; g >= 0 && i < n; i++) {
        if (pci_to_probe[i] == g) {
            return i;
        }
    }

    return -1;
}

/* The PCI indices of the listed GPUs.  A UUID token names its GPU by probe
 * index, which is mapped back to a PCI index; -1 for a GPU listed twice. */
static int parse_visible(const char *visible, const int *pci_to_probe, const uint8_t (*uuids)[16],
                         int n, int *pci_index) {
    bool uuid_kind = false;
    int count = 0;
    const char *p = visible;

    for (;;) {
        const char *end = strchr(p, ',');
        int v;

        end = end != nullptr ? end : p + strlen(p);
        while (p < end && (*p == ' ' || *p == '\t')) {
            p++;
        }

        bool is_uuid = end - p >= 4 && strncmp(p, "GPU-", 4) == 0;
        if (count > 0 && is_uuid != uuid_kind) {
            break;
        }

        uuid_kind = is_uuid;
        if (is_uuid) {
            v = uuid_pci_index(p + 4, end, pci_to_probe, uuids, n);
        } else {
            char *num_end = nullptr;
            long l = strtol(p, &num_end, 10);

            v = num_end == p || l < 0 || l >= n ? -1 : (int)l;
        }

        if (v < 0) {
            break;
        }

        for (int i = 0; i < count; i++) {
            if (pci_index[i] == v) {
                return -1;
            }
        }

        pci_index[count++] = v;
        if (*end != ',') {
            break;
        }

        p = end + 1;
    }

    return count;
}

/* pci_to_probe[k] is the probe index of the GPU with the k-th lowest PCI key. */
static void pci_rank(const uint64_t *pci_keys, int n, int *pci_to_probe) {
    for (int i = 0; i < n; i++) {
        int j = i;
        pci_to_probe[i] = i;
        while (j > 0 && pci_keys[pci_to_probe[j - 1]] > pci_keys[pci_to_probe[j]]) {
            int tmp = pci_to_probe[j - 1];
            pci_to_probe[j - 1] = pci_to_probe[j];
            pci_to_probe[j] = tmp;
            j--;
        }
    }
}

int mc__device_ordinals(const uint64_t *pci_keys, const uint8_t (*uuids)[16], int n,
                        const char *visible, int *ord_to_probe) {
    int pci_to_probe[MC_MAX_DEVICES];
    int pci_index[MC_MAX_DEVICES];
    int count;

    pci_rank(pci_keys, n, pci_to_probe);
    if (visible == nullptr) {
        for (int i = 0; i < n; i++) {
            ord_to_probe[i] = pci_to_probe[i];
        }

        return n;
    }

    /* Map the PCI indices in the list to probe indices. */
    count = parse_visible(visible, pci_to_probe, uuids, n, pci_index);
    if (count < 0) {
        return -1;
    }

    for (int i = 0; i < count; i++) {
        ord_to_probe[i] = pci_to_probe[pci_index[i]];
    }

    return count;
}

mc_status_t mc__device_attribute(const mc_dev_info_t *dev, int attr, int *value) {
    /* CUDA attribute numbers (cuda.h CU_DEVICE_ATTRIBUTE_*). */
    enum {
        ATTR_PCI_BUS_ID = 33,
        ATTR_PCI_DEVICE_ID = 34,
        ATTR_MULTIPROCESSOR_COUNT = 16,
        ATTR_PCI_DOMAIN_ID = 50,
        ATTR_COMPUTE_CAPABILITY_MAJOR = 75,
        ATTR_COMPUTE_CAPABILITY_MINOR = 76,
        ATTR_TEXTURE_PITCH_ALIGNMENT = 51,
        ATTR_MANAGED_MEMORY = 83,
    };

    if (attr < 1) {
        return MC_EINVAL;
    }

    switch (attr) {
    case ATTR_PCI_BUS_ID:
        *value = (int)dev->pci_bus;
        return MC_OK;
    case ATTR_PCI_DEVICE_ID:
        *value = (int)dev->pci_device;
        return MC_OK;
    case ATTR_PCI_DOMAIN_ID:
        *value = (int)dev->pci_domain;
        return MC_OK;
    case ATTR_COMPUTE_CAPABILITY_MAJOR:
        *value = (int)(dev->sm_version >> 8);
        return MC_OK;
    case ATTR_COMPUTE_CAPABILITY_MINOR:
        *value = (int)(dev->sm_version & 0xffu);
        return MC_OK;
    case ATTR_TEXTURE_PITCH_ALIGNMENT:
        /* measured: A2 615.71.09; varies with the GPU. */
        *value = 32;
        return MC_OK;
    case ATTR_MANAGED_MEMORY:
        /* measured: A2 615.71.09; varies with the GPU (both A2 devices read 1). */
        *value = 1;
        return MC_OK;
    case ATTR_MULTIPROCESSOR_COUNT:
        /* SMs per TPC times the TPCs in the enabled GPCs. */
        *value = (int)(dev->tpc_count * dev->sm_per_tpc);
        return MC_OK;
    default:
        return MC_EUNSUPPORTED;
    }
}
