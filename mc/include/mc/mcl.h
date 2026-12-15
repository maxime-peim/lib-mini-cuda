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
 * libmc (the SDK include paths in cmake/LibmcNvidia.cmake).  Two checks hold that:
 *   - The symbols live in an MCL_<release> version node named after the
 *     release libmc was built for, so a binary linked against one libmc
 *     does not load against a libmc built for another.
 *   - The entry points that start using driver structs -- mcl_session_open,
 *     mcl_session_adopt, mcl_uvm_open -- are macros that pass the release
 *     of the headers the consumer compiled against (NV_VERSION_STRING), and
 *     return NV_ERR_NOT_SUPPORTED unless it is libmc's.  The version node
 *     alone cannot catch a consumer compiled against other headers.
 *
 * Consumers opt in with MCL_ENABLE_UNSTABLE_API=1.
 */
#ifndef MC_MCL_H
#define MC_MCL_H

#if !defined(MCL_ENABLE_UNSTABLE_API) || !MCL_ENABLE_UNSTABLE_API
#error "mcl.h has no stability contract; define MCL_ENABLE_UNSTABLE_API=1"
#endif

#include <mc/mc.h> /* MC_API */

#include <nvtypes.h>

#include <nvos.h> /* NVOS02_PARAMETERS */
#include <nvstatus.h>

/* NV_VERSION_STRING: the release these headers belong to.  The header
 * defines it only for UNIX builds, which it tells by NV_LINUX. */
#ifndef NV_LINUX
#define NV_LINUX 1
#define MCL_DEFINED_NV_LINUX
#endif
#include <nvUnixVersion.h>
#ifdef MCL_DEFINED_NV_LINUX
#undef NV_LINUX
#undef MCL_DEFINED_NV_LINUX
#endif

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
    MCL_IOCTL_PRE = 0,  /* before the syscall; the hook may edit `arg` */
    MCL_IOCTL_POST = 1, /* after it; `result` and errno are the syscall's */
} mcl_ioctl_phase_t;

typedef void (*mcl_ioctl_hook_t)(void *user, mcl_ioctl_phase_t phase, int fd, unsigned long request,
                                 void *arg, int result);

/* Install a process-wide hook, or remove it with NULL.  Not thread-safe,
 * like the rest of libmc.  The hook runs inside libmc's calls, so it must
 * not call back into libmc or mcl (mcl_ioctl would recurse into it), close
 * `fd`, or change the hook; it may read and edit `arg`. */
MC_API void mcl_set_ioctl_hook(mcl_ioctl_hook_t hook, void *user);

/* ── Sessions ───────────────────────────────────────────────────────────
 *
 * A session is a control fd and an RM client.  An opened session owns both
 * and releases them on close.  An adopted one borrows them: close forgets
 * them and never frees the client or closes the fd, so close it before
 * whatever owns them (mc_fini for a context's).  In an adopted client, free
 * only the objects you allocated. */
typedef struct mcl_session mcl_session_t;

/* Open /dev/nvidiactl, check that the loaded driver is the release libmc
 * was built for (NV_ERR_NOT_SUPPORTED if not), and allocate an RM client. */
#define mcl_session_open(out) mcl_session_open_v(NV_VERSION_STRING, (out))
/* Borrow an existing control fd and client, e.g. a live libmc context's
 * (mc_interop.h).  NV_ERR_INVALID_ARGUMENT for a negative fd or a 0 client;
 * nothing is issued to the driver. */
#define mcl_session_adopt(ctl_fd, h_client, out)                                                   \
    mcl_session_adopt_v(NV_VERSION_STRING, (ctl_fd), (h_client), (out))
MC_API void mcl_session_close(mcl_session_t *s);

/* -1 and 0 for a NULL session. */
MC_API int mcl_session_ctl_fd(const mcl_session_t *s);
MC_API NvHandle mcl_session_client(const mcl_session_t *s);

/* What the macros above call.  `headers` is the release the caller's
 * driver headers belong to. */
MC_API NV_STATUS mcl_session_open_v(const char *headers, mcl_session_t **out);
MC_API NV_STATUS mcl_session_adopt_v(const char *headers, int ctl_fd, NvHandle h_client,
                                     mcl_session_t **out);

/* ── Raw RM ─────────────────────────────────────────────────────────────
 *
 * Each returns RM's status, or NV_ERR_OPERATING_SYSTEM when the syscall
 * itself failed (errno is set).  The params are the driver's own structs.
 *
 * Handles: 0 asks for one nobody else uses.  An explicit handle is yours to
 * keep unique in the client; in a libmc context's client, stay out of
 * 0xf0000000 and up, where libmc picks its own. */

/* NV_ESC_RM_ALLOC (NVOS64).  *inout_handle == 0 lets RM choose a handle
 * that is free in the client; the chosen handle is written back on NV_OK.
 * RM allocates NV01_DEVICE_0 only for a GPU whose /dev/nvidia<N> the
 * process holds open (NV_ERR_INSUFFICIENT_PERMISSIONS otherwise); mcl does
 * not hold one for you. */
MC_API NV_STATUS mcl_rm_alloc(mcl_session_t *s, NvHandle parent, NvU32 hclass, void *params,
                              NvHandle *inout_handle);

/* NV_ESC_RM_FREE of `handle` under `parent`: RM's status, or NV_ERR_OPERATING_SYSTEM
 * when the syscall failed. */
MC_API NV_STATUS mcl_rm_free(mcl_session_t *s, NvHandle parent, NvHandle handle);

/* NV_ESC_RM_CONTROL (NVOS54) on `object`. */
MC_API NV_STATUS mcl_rm_control(mcl_session_t *s, NvHandle object, NvU32 cmd, void *params,
                                NvU32 params_size);

/* `gpu` is the N of /dev/nvidia<N>.  The calls that take it open a fresh fd
 * on that node themselves, the way RM requires. */

/* NV_ESC_RM_ALLOC_MEMORY (NVOS02): system memory (NV01_MEMORY_SYSTEM) and
 * OS descriptors (NV01_MEMORY_SYSTEM_OS_DESCRIPTOR).  Fill `p` but hRoot,
 * which is set to the session's client.  RM cannot pick the handle on this
 * path, so a 0 hObjectNew gets one of libmc's, retried on a clash; p comes
 * back as RM returned it.  With `out_mmap_fd`, the fd to mmap the
 * allocation through at offset 0 is returned on NV_OK; close it after
 * mmap. */
MC_API NV_STATUS mcl_rm_alloc_memory(mcl_session_t *s, int gpu, NVOS02_PARAMETERS *p,
                                     int *out_mmap_fd);

/* NV_ESC_RM_MAP_MEMORY (NVOS33) plus the mmap: map [offset, offset+length)
 * of `memory` for the CPU, wherever the kernel puts it or at `want_va`.
 * `want_va` is MAP_FIXED: whatever was mapped there is replaced without a
 * word.  `flags` are NVOS33_FLAGS_*.  *out_rm_address is RM's key for the
 * mapping; keep it to unmap later, since without it the mapping lasts
 * until `memory` is freed.
 *
 * `gpu` names the node the mmap goes through, and RM is strict about it
 * (nv_add_mapping_context_to_file): the GPU for memory behind its BARs
 * (vidmem, register windows), MCL_MAP_SYSMEM for system memory, which RM
 * maps through the control device.  The wrong one is
 * NV_ERR_INVALID_ARGUMENT. */
#define MCL_MAP_SYSMEM (-1)
MC_API NV_STATUS mcl_rm_map_memory(mcl_session_t *s, int gpu, NvHandle device, NvHandle memory,
                                   NvU64 offset, NvU64 length, NvU32 flags, void *want_va,
                                   void **out_cpu, NvP64 *out_rm_address);

/* NV_ESC_RM_UNMAP_MEMORY (NVOS34), then munmap(cpu, length) whatever RM
 * said, so the address range is released either way; the status is RM's.
 * Only for mappings made by mcl_rm_map_memory: a plain munmap inside
 * libmc's VA pool leaves a hole the pool cannot refill. */
MC_API NV_STATUS mcl_rm_unmap_memory(mcl_session_t *s, NvHandle device, NvHandle memory,
                                     NvP64 rm_address, void *cpu, NvU64 length);

/* ── Raw UVM ────────────────────────────────────────────────────────────
 *
 * A UVM fd acts on the address space of the process that initialized it,
 * whoever issues the ioctl.  An fd initialized elsewhere -- a context's
 * (mc_interop_fd) or another process's -- is used as it is: initializing
 * and registering GPUs and VA spaces happen once per fd, by its owner.
 * There is nothing to adopt.  Received over SCM_RIGHTS, it lets this
 * process map its own memory into the owner's VA space with
 * mcl_uvm_map_external, its own RM fd and client (mc_mcl_xproc_demo).
 *
 * MCL_IOCTL issues a UVM ioctl with the driver's own params struct (uvm_ioctl.h),
 * through mcl_ioctl and its hook.  Every UVM params struct ends in rmStatus, so
 * it returns that, or NV_ERR_OPERATING_SYSTEM when the syscall failed.  RM
 * structs keep their status word in `status`: their callers pass that to
 * mcl_ioctl_status.  `params` is evaluated twice; pass a plain pointer.
 *
 *     UVM_FREE_PARAMS p = {.base = va};
 *     NV_STATUS st = MCL_IOCTL(uvm_fd, UVM_FREE, &p);
 */
/* The status word goes by pointer: read as a by-value argument, it could be read
 * before mcl_ioctl runs, since argument order is unspecified. */
static inline NV_STATUS mcl_ioctl_status(int result, const NV_STATUS *rm_status) {
    return result != 0 ? NV_ERR_OPERATING_SYSTEM : *rm_status;
}

#define MCL_IOCTL(uvm_fd, request, params)                                                         \
    mcl_ioctl_status(mcl_ioctl((uvm_fd), (request), (params)), &(params)->rmStatus)

/* Open /dev/nvidia-uvm and initialize it for this process.  *out_mm_fd is
 * -1 where the driver needs no mm fd; otherwise keep it open while the
 * address space is in use and close it before the UVM fd. */
#define mcl_uvm_open(out_uvm_fd, out_mm_fd)                                                        \
    mcl_uvm_open_v(NV_VERSION_STRING, (out_uvm_fd), (out_mm_fd))
MC_API NV_STATUS mcl_uvm_open_v(const char *headers, int *out_uvm_fd, int *out_mm_fd);

/* The two halves of a remap, on an existing external range
 * (UVM_CREATE_EXTERNAL_RANGE) and one GPU.  The UUID is the instance UUID
 * the GPU was registered with (mc_interop_gpu_uuid for a context). */
/* UVM_UNMAP_EXTERNAL: drop the GPU mappings of [base, base+length).  The
 * range stays, ready for another map. */
MC_API NV_STATUS mcl_uvm_unmap_external(int uvm_fd, const NvU8 gpu_uuid[16], NvU64 base,
                                        NvU64 length);

/* UVM_MAP_EXTERNAL_ALLOCATION: map [offset, offset+length) of `memory` at
 * `base`, read-write-atomic with default caching.  UVM resolves `client`
 * and `memory` through `rm_fd`, an RM fd the client is registered on.
 * For other attributes or several GPUs, fill the params and use
 * MCL_IOCTL. */
MC_API NV_STATUS mcl_uvm_map_external(int uvm_fd, const NvU8 gpu_uuid[16], NvU64 base, NvU64 length,
                                      NvU64 offset, int rm_fd, NvHandle client, NvHandle memory);

#ifdef __cplusplus
}
#endif

#endif /* MC_MCL_H */
