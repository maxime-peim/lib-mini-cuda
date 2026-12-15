/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/device_table.h — the per-GPU facts mc_driver_init reads once, and
 * the pure rules that answer device queries from them.  No RM calls here:
 * gpu/init.c fills the table, gpu/device_table.c answers from it.
 */
#ifndef MC_GPU_DEVICE_TABLE_H
#define MC_GPU_DEVICE_TABLE_H

#include <mc/mc.h>

#include <stddef.h>
#include <stdint.h>

/* Upper bound on GPUs one process attaches; libcuda's NV_MAX_DEVICES. */
#define MC_MAX_DEVICES 32

/* What libcuda's table holds for one GPU.  Filled by mc_driver_init. */
typedef struct {
    uint32_t gpu_id;       /* RM gpuId (GPU_GET_PROBED_IDS), e.g. 0x5e00 */
    uint32_t minor;        /* /dev/nvidia<minor> (GPU_GET_ID_INFO_V2 deviceInstance) */
    uint32_t pci_domain;   /* CARD_INFO for the minor */
    uint32_t pci_bus;      /* CARD_INFO for the minor */
    uint32_t pci_device;   /* CARD_INFO slot */
    uint32_t pci_function; /* CARD_INFO function */
    uint8_t uuid[16];      /* GPU_GET_GID_INFO, binary */
    char name[64];         /* GPU_GET_NAME_STRING, ASCII */
    uint64_t total_mem;    /* FB_GET_INFO_V2 HEAP_SIZE, in bytes */
    uint32_t sm_version;   /* GR_GET_INFO SM_VERSION: major << 8 | minor */
    uint32_t sm_per_tpc;   /* GR_GET_INFO LITTER_NUM_SM_PER_TPC */
    uint32_t tpc_count;    /* sum of popcount(GR_GET_TPC_MASK) over GPCs */
} mc_dev_info_t;

/* Three index spaces name a GPU, and the names keep them apart.  A probe index
 * is a GPU's slot in the table mc_driver_init fills (RM's GET_PROBED_IDS
 * order).  A PCI index is its rank in ascending PCI address order.  A CUDA
 * ordinal is its place in the visible list.  `ord_to_probe` maps the last
 * to the first.
 *
 * Fill `ord_to_probe` with the probe index of each visible GPU, in CUDA
 * ordinal order.  `pci_keys[i]` is the sort key of probed GPU i (its PCI
 * address packed, domain high), `uuids[i]` its UUID, and `visible` is
 * CUDA_VISIBLE_DEVICES (nullptr when unset).  Returns the number of
 * ordinals (at most n), or -1 when the list names a GPU twice.
 *
 * libcuda's parser, measured on two A2s (cards/init/cuDeviceEnumeration.md):
 * an index counts GPUs in ascending PCI order, which both CUDA_DEVICE_ORDER
 * values give here (FASTEST_FIRST is untested on identical GPUs); the first
 * token sets the list's kind, an index (leading blanks and trailing junk
 * allowed, as strtol) or "GPU-" and a prefix of the UUID's hex digits, in
 * either case, dashes ignored, that names one GPU only; a token of the other
 * kind, out of range or matching no GPU or several ends the list. */
int mc__device_ordinals(const uint64_t *pci_keys, const uint8_t (*uuids)[16], int n,
                        const char *visible, int *ord_to_probe);

/* The value of CUDA device attribute `attr` for `dev`, from the table alone.
 * MC_OK, MC_EUNSUPPORTED for an attribute the table does not source (any
 * CUDA attribute number not listed in device_table.c), or MC_EINVAL for a
 * number below 1, which no CUDA attribute has. */
mc_status_t mc__device_attribute(const mc_dev_info_t *dev, int attr, int *value);

#endif /* MC_GPU_DEVICE_TABLE_H */
