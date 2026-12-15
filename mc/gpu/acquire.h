/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/acquire.h — a context or a peer link taking a GPU, implemented by
 * gpu/acquire.c.
 */
#ifndef MC_GPU_ACQUIRE_H
#define MC_GPU_ACQUIRE_H

#include "gpu/gpu.h"

#include <mc/mc.h>

/* The GPU behind CUDA ordinal `ordinal`, running mc_driver_init first if it
 * has not run.  The GPU's first context registers its VA space with UVM and
 * boosts its clocks, as libcuda's first cuCtxCreate does.  MC_EINVAL for a
 * bad ordinal, otherwise mc_driver_init's status. */
mc_status_t mc__gpu_acquire(int ordinal, const mc_gpu_t **out);

/* Undo one mc__gpu_acquire.  The GPU's last context clears the boost and
 * unregisters the VA space, as libcuda's last cuCtxDestroy does, unless a
 * peer link still holds it. */
void mc__gpu_release(const mc_gpu_t *gpu);

/* Peer access from the GPU behind CUDA ordinal `peer` to memory of `owner`,
 * held per unordered pair of GPUs while any pool grants across it, in either
 * direction, as libcuda holds it (cards/memory/cuMemPoolSetAccess.md in
 * libcuda-research): the pair's first link registers the peer's VA space
 * unless a context or another link has, then makes the NV50_P2P object and
 * enables peer access.  *out is the peer's view.
 * MC_EINVAL for a bad ordinal, MC_EIOCTL when RM or UVM refuses. */
mc_status_t mc__gpu_peer_link(const mc_gpu_t *owner, int peer, const mc_gpu_t **out);

/* Undo one mc__gpu_peer_link: the pair's last link disables peer access,
 * frees the NV50_P2P object and, when nothing else holds it, unregisters the
 * VA space of the GPU the pair's first link registered. */
void mc__gpu_peer_unlink(const mc_gpu_t *owner, const mc_gpu_t *peer);

#endif /* MC_GPU_ACQUIRE_H */
