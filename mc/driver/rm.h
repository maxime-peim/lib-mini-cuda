/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/rm.h — the RM ioctl wrappers.  The generic escapes are declared here
 * and implemented by driver/rm.c; the memory, channel and device wrappers are in
 * rm_memory.h, rm_channel.h and rm_info.h, which this header includes so that a
 * caller needs only this one.  Library-internal: none of these are exported from
 * libmc.so (see mc/libmc.map).
 *
 * Suffixes, the same in uvm.h:
 *   _at           the caller picks the VA the mapping lands at (for an OS
 *                 descriptor, the host pages it describes).
 *   _with_handle  the caller picks the RM handle; 0 lets RM choose one.
 *   no suffix     the driver picks both.
 * A wrapper that acts on a VA range that already exists, such as a free or an
 * advice call, takes a base but has no suffix: it does not place anything.
 *
 * Every wrapper returns the NV_STATUS of what it did: RM's own status, or
 * NV_ERR_OPERATING_SYSTEM when the syscall failed (errno is logged).  Results come
 * back through trailing out-parameters, which are written only on NV_OK.
 */
#ifndef MC_DRIVER_RM_H
#define MC_DRIVER_RM_H

#include <nvtypes.h>

#include <nvstatus.h>

#include <stddef.h>

/* The ioctl request for RM escape `esc` carrying a parameter struct of type
 * `type`: the escape number is the low byte of the request, as RM reads it. */
#define MC_RM_IOWR(esc, type) _IOWR('F', (esc) & 0xff, type)

typedef enum {
    MC_RM_VERSION_ERROR = -1,
    MC_RM_VERSION_OK = 0,
    MC_RM_VERSION_MISMATCH = 1,
} mc_rm_version_result_t;

/* Ask nvidia.ko whether it is release `expected`, before any RM object
 * exists.  On MC_RM_VERSION_MISMATCH, `actual` holds the loaded release. */
mc_rm_version_result_t mc__rm_check_driver_version(int ctl_fd, const char *expected, char *actual,
                                                   size_t actual_size);

/* A fresh client handle libmc picks for an object it allocates. */
NvHandle mc__rm_new_handle(void);

/* NV_ESC_RM_FREE of `h_target` under `h_parent`, logged and not retried.  Teardown
 * carries on past a failure, so this only reports it. */
NV_STATUS mc__rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent, NvHandle h_target,
                             const char *label);

/* NV_ESC_RM_DUP_OBJECT: `h_src` of client `root` duplicated as `h_new` under
 * `parent`, the same client's (NVOS55_PARAMETERS, nvos.h). */
NV_STATUS mc__rm_dup_object(int ctl_fd, NvHandle root, NvHandle parent, NvHandle h_new,
                            NvHandle h_src);

/* NV_ESC_RM_ALLOC of `hclass` under `parent`, with a handle libmc picks. */
NV_STATUS mc__rm_alloc(int ctl_fd, NvHandle root, NvHandle parent, NvU32 hclass, void *alloc_params,
                       NvHandle *out_handle);

/* mc__rm_alloc with the caller's handle; 0 lets RM choose one that is free in the
 * client and write it back to hObjectNew. */
NV_STATUS mc__rm_alloc_with_handle(int ctl_fd, NvHandle root, NvHandle parent, NvU32 hclass,
                                   void *alloc_params, NvHandle handle, NvHandle *out_handle);

/* A root client; RM picks its handle. */
NV_STATUS mc__rm_alloc_root(int ctl_fd, NvHandle *out_client);

/* A FERMI_VASPACE_A (`hclass`) GPU VA space.  `flags` is the caller's: an
 * externally owned one for UVM, 0 for a carrier. */
NV_STATUS mc__rm_alloc_vaspace(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle device,
                               NvU32 flags, NvHandle *out_handle);

/* NV_ESC_RM_CONTROL on `object`, the one control every typed wrapper goes through. */
NV_STATUS mc__rm_control(int ctl_fd, NvHandle client, NvHandle object, NvU32 cmd, void *params,
                         NvU32 params_size);

/* NV_ESC_REGISTER_FD: link the /dev/nvidiaN fd `dev_fd` to the control fd, so RM
 * finds the client for ioctls on it. */
NV_STATUS mc__rm_register_client_fd(int ctl_fd, int dev_fd);

#include "driver/rm_channel.h"
#include "driver/rm_info.h"
#include "driver/rm_memory.h"

#endif /* MC_DRIVER_RM_H */
