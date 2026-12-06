/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mcl.h — the raw driver layer under libmc.  Unstable by design.
 *
 * mcl forwards requests to NVIDIA's RM and UVM interfaces with the driver's
 * own structs, so anything the driver can do is reachable without changing
 * the library.  It does not build an object tree, choose classes or enforce
 * libmc's invariants (Paper-F1, submission order): that is libmc's job, and
 * a caller of mcl owns its own tree and teardown order.
 *
 * Stability: none across driver releases.  The structs are the target
 * release's own, so a consumer compiles against the same driver source as
 * libmc (the SDK include paths in the Makefile) and links against symbols
 * in the MCL_<release> version node.  A consumer built for one release
 * fails to load against a libmc built for another, rather than passing a
 * struct of the wrong layout.
 *
 * Consumers opt in with MCL_ENABLE_UNSTABLE_API=1.
 */
#ifndef MC_MCL_H
#define MC_MCL_H

#if !defined(MCL_ENABLE_UNSTABLE_API) || !MCL_ENABLE_UNSTABLE_API
#  error "mcl.h has no stability contract; define MCL_ENABLE_UNSTABLE_API=1"
#endif

#include <mc/mc.h> /* MC_API */

#include "nvtypes.h"
#include "nvstatus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── The ioctl choke point ──────────────────────────────────────────────
 *
 * Every RM and UVM ioctl libmc issues, including those inside mc_init,
 * goes through mcl_ioctl, and so through the hook.  Returns what ioctl(2)
 * returns; the driver's own status is inside the param struct. */
MC_API int mcl_ioctl(int fd, unsigned long request, void *arg);

typedef enum {
    MCL_IOCTL_PRE  = 0, /* before the syscall; the hook may edit `arg` */
    MCL_IOCTL_POST = 1, /* after it; `result` and errno are the syscall's */
} mcl_ioctl_phase_t;

typedef void (*mcl_ioctl_hook_t)(void *user, mcl_ioctl_phase_t phase, int fd,
                                 unsigned long request, void *arg, int result);

/* Install a process-wide hook, or remove it with NULL.  Not thread-safe,
 * like the rest of libmc. */
MC_API void mcl_set_ioctl_hook(mcl_ioctl_hook_t hook, void *user);

/* ── Sessions ───────────────────────────────────────────────────────────
 *
 * A session is a control fd and an RM client.  An opened session owns both
 * and releases them on close.  An adopted one borrows them: close forgets
 * them and never frees the client or closes the fd. */
typedef struct mcl_session mcl_session_t;

/* Open /dev/nvidiactl, check that the loaded driver is the release libmc
 * was built for (NV_ERR_NOT_SUPPORTED if not), and allocate an RM client. */
MC_API NV_STATUS mcl_session_open(mcl_session_t **out);
/* Borrow an existing control fd and client, e.g. a live libmc context's
 * (mc_interop.h).  Nothing is checked or allocated. */
MC_API NV_STATUS mcl_session_adopt(int ctl_fd, NvHandle h_client,
                                   mcl_session_t **out);
MC_API void      mcl_session_close(mcl_session_t *s);
MC_API int       mcl_session_ctl_fd(const mcl_session_t *s);
MC_API NvHandle  mcl_session_client(const mcl_session_t *s);

/* ── Raw RM ─────────────────────────────────────────────────────────────
 *
 * Each returns RM's status, or NV_ERR_OPERATING_SYSTEM when the syscall
 * itself failed (errno is set).  The params are the driver's own structs. */

/* NV_ESC_RM_ALLOC (NVOS64).  *inout_handle == 0 lets RM choose a handle
 * that is free in the client, which is the safe choice in a client someone
 * else also allocates in; the chosen handle is written back on NV_OK.
 * RM allocates NV01_DEVICE_0 only for a GPU whose /dev/nvidia<N> the
 * process holds open (NV_ERR_INSUFFICIENT_PERMISSIONS otherwise). */
MC_API NV_STATUS mcl_rm_alloc(mcl_session_t *s, NvHandle parent, NvU32 hclass,
                              void *params, NvHandle *inout_handle);
MC_API NV_STATUS mcl_rm_free(mcl_session_t *s, NvHandle parent,
                             NvHandle handle);
/* NV_ESC_RM_CONTROL (NVOS54) on `object`. */
MC_API NV_STATUS mcl_rm_control(mcl_session_t *s, NvHandle object, NvU32 cmd,
                                void *params, NvU32 params_size);

#ifdef __cplusplus
}
#endif

#endif /* MC_MCL_H */
