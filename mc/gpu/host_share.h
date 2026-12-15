/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/host_share.h — pinned host memory every GPU with a context maps,
 * implemented by gpu/host_share.c.
 */
#ifndef MC_GPU_HOST_SHARE_H
#define MC_GPU_HOST_SHARE_H

#include "gpu/gpu.h"

#include <nvtypes.h>

#include <nvstatus.h>

/* Share the UVM range of pinned host memory at `base`, just mapped for its
 * owner's GPU from `h_mem` at `offset`, with every other GPU that has a
 * context: duplicated into that GPU's device and mapped for it, as libcuda's
 * host memory is the process's.  GPUs whose first context comes later map it
 * then.  On failure no other GPU maps it. */
NV_STATUS mc__host_share(const mc_gpu_t *owner, NvHandle h_mem, NvU64 base, NvU64 length,
                         NvU64 offset);

/* Before the range at `base` is freed: unmap it from the other GPUs and free
 * their duplicates.  Nothing for a range never shared. */
void mc__host_unshare(NvU64 base);

/* The range at `base` stays while the memory handle it was shared from goes:
 * GPUs whose first context comes later duplicate `h_mem`, which maps it from
 * `offset`.  The GPUs already mapping it keep their duplicates. */
void mc__host_rehandle(NvU64 base, NvHandle h_mem, NvU64 offset);

/* Call with the state lock held.  A GPU's first context (probe index `gi`):
 * every host range another GPU's context made is mapped for it.  On failure
 * none is. */
NV_STATUS mc__host_ranges_join(int gi);

/* Call with the state lock held.  A GPU's last context: its mappings of the
 * other GPUs' host ranges go. */
void mc__host_ranges_leave(int gi);

#endif /* MC_GPU_HOST_SHARE_H */
