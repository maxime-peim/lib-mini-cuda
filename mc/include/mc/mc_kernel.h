/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Kernel modules: loading a cubin, looking up a kernel, and launching it.
 */
#ifndef MC_KERNEL_H
#define MC_KERNEL_H

#include <mc/mc_types.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Kernels ──────────────────────────────────────────────────────────────
 *
 * A module is a cubin: nvcc -cubin -arch=sm_XY, for an SM of the GPU's major
 * version and at most its minor one (mc_sm_version).  Its kernels run in
 * the context's VA space, so they address mc_malloc_* allocations, device and
 * host.
 *
 * Loading refuses, with MC_EUNSUPPORTED, a module with relocations, with global
 * or constant data other than the parameter bank (bank 0), or whose GPU lacks
 * MC_FEAT_KERNEL_LAUNCH.  A module that uses local memory (a stack or spilled
 * registers) loads, but launching that kernel returns MC_EUNSUPPORTED. */
typedef struct mc_module mc_module_t;
typedef struct mc_function mc_function_t;

/* Load a cubin image.  The image is copied; the caller may free it.
 *   MC_EINVAL      — a null argument, a bad ELF header, or a bad bank 0 or
 *                    parameter layout.
 *   MC_EUNSUPPORTED — as above: relocations, global or constant data outside
 *                    bank 0, or no MC_FEAT_KERNEL_LAUNCH.
 *   MC_EARCH       — the SM major version differs from the GPU's, or the cubin's
 *                    minor version is higher.
 *   MC_EALLOC      — the module's memory could not be made. */
MC_API mc_status_t mc_module_load_data(mc_ctx_t *ctx, const void *image, size_t len,
                                       mc_module_t **out_module);

/* Wait for queued work, then free the module and its functions.  MC_EINVAL for a
 * module this context does not hold; a NULL module is MC_OK. */
MC_API mc_status_t mc_module_unload(mc_module_t *module);

/* Look up a kernel by its (extern "C" or mangled) name.  MC_EINVAL for a null
 * argument or a module with no kernel of that name. */
MC_API mc_status_t mc_module_get_function(mc_module_t *module, const char *name,
                                          mc_function_t **out_function);

/* Queue a launch on `stream` (NULL for the default stream) and return once it is
 * published.  `params` points at each kernel argument in order, as cuLaunchKernel's
 * kernelParams; `shared_bytes` is the dynamic shared memory per block.
 *   MC_EINVAL      — a null function; null params for a kernel with parameters;
 *                    grid or block dimensions out of range; shared memory over
 *                    the limit or no shared-memory configuration; a stream of
 *                    another context.
 *   MC_EUNSUPPORTED — the kernel uses local memory.
 *   MC_EIOCTL      — the context has no compute channel.
 *   MC_EILLEGAL_ADDRESS, MC_ELAUNCH_FAILED — the ring wait fails: the GPU
 *                  reported an error (mc_types.h). */
MC_API mc_status_t mc_launch_kernel(mc_function_t *function, uint32_t grid_x, uint32_t grid_y,
                                    uint32_t grid_z, uint32_t block_x, uint32_t block_y,
                                    uint32_t block_z, uint32_t shared_bytes, mc_stream_t *stream,
                                    void **params);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_KERNEL_H */
