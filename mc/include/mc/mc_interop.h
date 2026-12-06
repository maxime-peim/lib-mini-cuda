/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_interop.h — reach the driver objects behind a live libmc context.
 *
 * Everything returned here is borrowed: the context keeps owning it, and
 * mc_fini frees and closes it.  Never free a handle or close an fd you got
 * from here.  Allocating more objects in the context's client is fine
 * (mcl_session_adopt with the control fd and client, then mcl_rm_alloc
 * with a handle of 0 so RM picks one libmc does not use); free them
 * before mc_fini.
 *
 * Stable: these name what a context is built from, not how.
 */
#ifndef MC_INTEROP_H
#define MC_INTEROP_H

#include <mc/mc.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MC_INTEROP_FD_CTL = 0, /* /dev/nvidiactl */
    MC_INTEROP_FD_DEV = 1, /* /dev/nvidia<N> of the context's GPU */
    MC_INTEROP_FD_UVM = 2, /* /dev/nvidia-uvm, if UVM was brought up */
} mc_interop_fd_t;

/* The fd, or -1 if the context has none of that kind. */
MC_API int mc_interop_fd(const mc_ctx_t *ctx, mc_interop_fd_t which);

typedef enum {
    MC_INTEROP_RM_CLIENT    = 0, /* NV01_ROOT */
    MC_INTEROP_RM_DEVICE    = 1, /* NV01_DEVICE_0 */
    MC_INTEROP_RM_SUBDEVICE = 2, /* NV20_SUBDEVICE_0 */
} mc_interop_rm_t;

/* The RM handle, or 0 for an unknown `which`. */
MC_API uint32_t mc_interop_rm_handle(const mc_ctx_t *ctx, mc_interop_rm_t which);

/* The FERMI_VASPACE_A handle behind `vas`, or 0 if it was not brought up. */
MC_API uint32_t mc_interop_rm_vaspace(const mc_ctx_t *ctx, mc_vas_t vas);

/* The GPU instance UUID UVM ioctls take.  MC_EINVAL if UVM is not up. */
MC_API mc_status_t mc_interop_gpu_uuid(const mc_ctx_t *ctx, uint8_t out[16]);

#ifdef __cplusplus
}
#endif

#endif /* MC_INTEROP_H */
