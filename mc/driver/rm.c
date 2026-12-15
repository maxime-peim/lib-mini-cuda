/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/rm.c — the generic RM escapes every driver file builds on: the release
 * check, NV_ESC_RM_ALLOC (RM's handle or the caller's), NV_ESC_RM_FREE,
 * NV_ESC_RM_CONTROL, the root client, the FERMI VA space object and
 * NV_ESC_REGISTER_FD.  The typed wrappers for memory, channels and device
 * queries are in rm_memory.c, rm_channel.c and rm_info.c.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

/* Driver-release configuration (tools/nvidia_conftest.sh, force-included by
 * the build).  Without it every MC_NV_HAVE_* test would read as 0. */
#ifndef MC_NV_HAVE_CHANNEL_HANDLE_VASPACE
#error "libmc must be compiled with the generated mc_nv_config.h (see cmake/LibmcNvidia.cmake)"
#endif

#include "base/log.h"
#include "driver/devnode.h"
#include "driver/rm.h"

#include <alloc/alloc_channel.h> /* NV_CHANNEL_ALLOC_PARAMS */
#include <class/cl0000.h>        /* NV01_ROOT */
#include <class/cl003e.h>        /* NV01_MEMORY_SYSTEM */
#include <class/cl0040.h>        /* NV01_MEMORY_LOCAL_USER */
#include <class/cl0071.h>        /* NV01_MEMORY_SYSTEM_OS_DESCRIPTOR */
#include <class/cl503c.h>        /* NV50_THIRD_PARTY_P2P */
#include <class/cl50a0.h>        /* NV50_MEMORY_VIRTUAL */
#include <class/cl90f1.h>        /* FERMI_VASPACE_A */
#include <class/cla06c.h>        /* KEPLER_CHANNEL_GROUP_A */
#include <class/clb0b5sw.h>      /* NVB0B5_ALLOCATION_PARAMETERS */
#include <class/clc661.h>        /* HOPPER_USERMODE_A */
#include <class/clc86f.h>        /* HOPPER_CHANNEL_GPFIFO_A */
#include <class/clc8b5.h>        /* HOPPER_DMA_COPY_A */
#include <class/clcbc0.h>        /* HOPPER_COMPUTE_A */
#include <ctrl/ctrl0000/ctrl0000client.h>
#include <ctrl/ctrl0000/ctrl0000unix.h>
#include <ctrl/ctrl0080/ctrl0080gpu.h> /* GPU_GET_CLASSLIST_V2 */
#include <ctrl/ctrl2080/ctrl2080fb.h>  /* FB_GET_INFO_V2 */
#include <ctrl/ctrl2080/ctrl2080gpu.h>
#include <ctrl/ctrl2080/ctrl2080mc.h>  /* MC_GET_ARCH_INFO */
#include <ctrl/ctrl503c.h>             /* REGISTER_VIDMEM, REGISTER_VA_SPACE */
#include <ctrl/ctrla06f/ctrla06fgpfifo.h>
#include <ctrl/ctrlc36f.h>
#include <nv-ioctl-numa.h> /* NV_ESC_NUMA_INFO, nv_ioctl_numa_info_t */
#include <nv-ioctl-numbers.h>
#include <nv-ioctl.h>
#include <nv-unix-nvos-params-wrappers.h>
#include <nv_escape.h>
#include <nvos.h>

#define MCL_ENABLE_UNSTABLE_API 1
#include <mc/mcl.h> /* mcl_ioctl_status, the one ioctl status helper */

/*
 * Enforce the exact RM/UVM ABI this build targets before creating any RM
 * objects.  In strict mode nvidia.ko reports a mismatch by returning an error,
 * marking the request recognized, and replacing versionString with its own
 * version.  Requiring all three signals avoids classifying an unrelated ioctl
 * failure as a version mismatch.
 */
mc_rm_version_result_t mc__rm_check_driver_version(int ctl_fd, const char *expected, char *actual,
                                                   size_t actual_size) {
    nv_ioctl_rm_api_version_t p = {};
    size_t expected_len;
    long r;

    if (actual != nullptr && actual_size > 0) {
        actual[0] = '\0';
    }

    if (ctl_fd < 0 || expected == nullptr) {
        errno = EINVAL;
        return MC_RM_VERSION_ERROR;
    }

    expected_len = strlen(expected);
    if (expected_len >= sizeof(p.versionString)) {
        errno = EINVAL;
        return MC_RM_VERSION_ERROR;
    }

    p.cmd = NV_RM_API_VERSION_CMD_STRICT;
    memcpy(p.versionString, expected, expected_len + 1);

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_CHECK_VERSION_STR, nv_ioctl_rm_api_version_t), &p);
    p.versionString[sizeof(p.versionString) - 1] = '\0';

    if (actual != nullptr && actual_size > 0) {
        snprintf(actual, actual_size, "%s", p.versionString);
    }

    if (p.reply != NV_RM_API_VERSION_REPLY_RECOGNIZED) {
        return MC_RM_VERSION_ERROR;
    }

    if (r == 0) {
        return strcmp(p.versionString, expected) == 0 ? MC_RM_VERSION_OK : MC_RM_VERSION_ERROR;
    }

    if (strcmp(p.versionString, expected) != 0) {
        return MC_RM_VERSION_MISMATCH;
    }

    return MC_RM_VERSION_ERROR;
}

/* ── Handles and status ──────────────────────────────────────────────────
 *
 * These wrap the RM escape ioctls.  Each returns the NV_STATUS of what it
 * did -- RM's own status, or NV_ERR_OPERATING_SYSTEM when the syscall
 * itself failed (errno is logged) -- and hands back handles, pointers and
 * VAs through out-parameters, which are written only on NV_OK.  They never
 * abort: this is a library, and a library has no business killing its
 * caller's process.
 *
 * Where a comment names a file and a check in the in-tree RM kernel
 * source, that is the cross-check or invariant being relied on.  Symbols
 * are named rather than line numbers, which drift between releases.
 */

/* Handle values are picked by the client (RM doesn't assign them); we
 * start at 0xf0000000 to stay clear of kernel-reserved low ranges.  A
 * handle space is process-local, so we never collide with other clients,
 * but every context shares the process's client: two threads in two
 * contexts draw from this counter at once, hence atomic. */
static atomic_uint g_next_handle = 0xf0000000U;

NvHandle mc__rm_new_handle(void) {
    return (NvHandle)atomic_fetch_add_explicit(&g_next_handle, 1, memory_order_relaxed);
}

NV_STATUS mc__rm_dup_object(int ctl_fd, NvHandle root, NvHandle parent, NvHandle h_new,
                            NvHandle h_src) {
    NVOS55_PARAMETERS p = {.hClient = root,
                           .hParent = parent,
                           .hObject = h_new,
                           .hClientSrc = root,
                           .hObjectSrc = h_src};
    long r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_DUP_OBJECT, NVOS55_PARAMETERS), &p);

    if (r != 0 || p.status != NV_OK) {
        MC_ERROR_LOG("rm_dup(0x%x -> 0x%x) r=%ld status=0x%x", h_src, h_new, r, (unsigned)p.status);
    }

    return mcl_ioctl_status(r, &p.status);
}

/*
 * mc__rm_free_handle — issue NV_ESC_RM_FREE on one handle in a teardown-
 * tolerant way.  Logs WARN on any failure and returns so subsequent
 * teardown steps still run: aborting halfway through cleanup leaves
 * worse kernel-side state than best-effort full teardown, so we must
 * NOT abort here.
 *
 * Params (per NVOS00_PARAMETERS in src/common/sdk/nvidia/inc/nvos.h):
 *   hRoot         = client handle (NV01_ROOT).
 *   hObjectParent = parent in the RM object tree (e.g. h_device for a
 *                   memory handle, h_client for the device/subdevice).
 *   hObjectOld    = the handle being freed.
 * When freeing the client itself, all three equal h_client.
 *
 * `label` is for log output only — descriptive strings ("h_channel",
 * "h_client") make the teardown trace readable.
 */
NV_STATUS mc__rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent, NvHandle h_target,
                             const char *label) {
    NVOS00_PARAMETERS p = {};
    long r;

    p.hRoot = h_root;
    p.hObjectParent = h_parent;
    p.hObjectOld = h_target;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_FREE, NVOS00_PARAMETERS), &p);
    if (r != 0) {
        MC_WARN_LOG("rm_free(%s=0x%x) syscall failed: %s", label, h_target, strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    if (p.status != NV_OK) {
        MC_WARN_LOG("rm_free(%s=0x%x) rmStatus=0x%x", label, h_target, (unsigned)p.status);
        return p.status;
    }

    MC_DEBUG_LOG("rm_free(%s=0x%x) ok", label, h_target);
    return NV_OK;
}

/*
 * Allocate an RM object using NV_ESC_RM_ALLOC (escape 0x2b).
 *
 * NV_ESC_RM_ALLOC accepts either NVOS21_PARAMETERS (32 B) or
 * NVOS64_PARAMETERS (48 B); we always use NVOS64, matching what libcuda
 * does.  NVOS64 routes through Nv04AllocWithAccessSecInfo() in escape.c,
 * which properly propagates the security context to GSP-RM; NVOS21 goes
 * through a legacy path that fails channel allocations with
 * NV_ERR_INVALID_OBJECT_PARENT (0x1f) on GSP clients.
 */
NV_STATUS mc__rm_alloc(int ctl_fd, NvHandle root, NvHandle parent, NvU32 hclass, void *alloc_params,
                       NvHandle *out_handle) {
    return mc__rm_alloc_with_handle(ctl_fd, root, parent, hclass, alloc_params, mc__rm_new_handle(),
                                    out_handle);
}

/* mc__rm_alloc with the caller's handle.  0 makes RM choose one that is free in
 * the client (clientAssignResourceHandle) and write it back to hObjectNew. */
NV_STATUS mc__rm_alloc_with_handle(int ctl_fd, NvHandle root, NvHandle parent, NvU32 hclass,
                                   void *alloc_params, NvHandle handle, NvHandle *out_handle) {
    NVOS64_PARAMETERS p = {};
    long r;

    p.hRoot = root;
    p.hObjectParent = parent;
    p.hObjectNew = handle;
    p.hClass = hclass;
    p.pAllocParms = (NvP64)(uintptr_t)alloc_params;
    p.pRightsRequested = 0;
    p.paramsSize = 0;
    p.flags = 0;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_ALLOC, NVOS64_PARAMETERS), &p);
    if (r != 0) {
        MC_ERROR_LOG("mc__rm_alloc(class=0x%x) syscall failed: %s", hclass, strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    if (p.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_alloc(class=0x%x) rmStatus=0x%x", hclass, p.status);
        return p.status;
    }

    *out_handle = p.hObjectNew;
    return NV_OK;
}

/*
 * REGISTER_FD links an nvidia0 fd to an nvidiactl fd so RM can find the
 * client context when an ioctl arrives on the device fd.  Every nvidia0
 * fd that ioctls will flow through must be registered once; the link
 * lives on the kernel-side file private until either fd closes.
 */
NV_STATUS mc__rm_register_client_fd(int ctl_fd, int dev_fd) {
    nv_ioctl_register_fd_t reg = {.ctl_fd = ctl_fd};
    long r;

    r = mcl_ioctl(dev_fd, MC_RM_IOWR(NV_ESC_REGISTER_FD, nv_ioctl_register_fd_t), &reg);
    if (r != 0) {
        MC_ERROR_LOG("REGISTER_FD: %s", strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    return NV_OK;
}

/* Issue a subdevice/channel control call (NV_ESC_RM_CONTROL, escape 0x2a). */
NV_STATUS mc__rm_control(int ctl_fd, NvHandle client, NvHandle object, NvU32 cmd, void *params,
                         NvU32 params_size) {
    NVOS54_PARAMETERS p = {};
    long r;

    p.hClient = client;
    p.hObject = object;
    p.cmd = cmd;
    p.params = (NvP64)(uintptr_t)params;
    p.paramsSize = params_size;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_CONTROL, NVOS54_PARAMETERS), &p);
    if (r != 0) {
        MC_ERROR_LOG("mc__rm_control(cmd=0x%x) syscall: %s", cmd, strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    /* NOT_SUPPORTED answers a capability question (cuInit's peer-atomics
     * query gets it on two A2s); a caller that cannot go on logs it. */
    if (p.status == NV_ERR_NOT_SUPPORTED) {
        MC_DEBUG_LOG("mc__rm_control(cmd=0x%x) not supported", cmd);
        return p.status;
    }

    if (p.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_control(cmd=0x%x) rmStatus=0x%x", cmd, p.status);
        return p.status;
    }

    return NV_OK;
}

/*
 * Allocate a FERMI_VASPACE_A (class 0x90f1) GPU VA space object.
 *
 * This VA space becomes the channel's GPU MMU page-table root.  Buffers
 * that the channel accesses (pushbuffer, src/dst, sema, GPFIFO ring) are
 * mapped into it by UVM.
 *
 * The IS_EXTERNALLY_OWNED flag is REQUIRED for UVM compatibility.  It
 * tells RM that an external driver (UVM) will manage the page tables.
 * Without this flag, UVM_REGISTER_GPU_VASPACE — which internally calls
 * nvGpuOpsDupAddressSpace — fails with NV_ERR_INVALID_FLAGS (0x29)
 * because nvGpuOpsDupAddressSpace in nv_gpu_ops.c rejects VA spaces that aren't
 * externally- owned.
 *
 * index = GPU_NEW requests a fresh VA space (vs. inheriting one).
 *
 * `flags` is the caller's choice, because the two VA-space kinds need
 * opposite ones:
 *   - NV_VASPACE_ALLOCATION_FLAGS_IS_EXTERNALLY_OWNED for the VA space UVM
 *     registers (the UVM contract above).
 *   - 0 for a carrier VA space.  NV04_MAP_MEMORY_DMA (and the underlying
 *     gvaspaceAlloc_IMPL in gpu_vaspace.c) refuses to allocate VA on any
 *     externally-owned VAS, even with NVOS46_FLAGS_DMA_OFFSET_FIXED.
 *
 * Note: NV04_MAP_MEMORY_DMA actually expects `hDma` to be an
 * NV50_MEMORY_VIRTUAL handle (with hVASpace pointing here), NOT this
 * VAS handle directly.  In the open tree, VaSpaceApi has no
 * `mapTo` override, so passing the VAS handle as `hDma` returns
 * NV_ERR_INVALID_OBJECT_HANDLE (resMapTo_IMPL default).  See
 * mc__rm_alloc_virtual_memory() below for the carrier allocation.
 */
NV_STATUS mc__rm_alloc_vaspace(int ctl_fd, NvU32 hclass, NvHandle root, NvHandle device,
                               NvU32 flags, NvHandle *out_handle) {
    NV_VASPACE_ALLOCATION_PARAMETERS vp = {};
    NVOS64_PARAMETERS p = {};
    long r;

    vp.index = NV_VASPACE_ALLOCATION_INDEX_GPU_NEW;
    vp.flags = flags;

    p.hRoot = root;
    p.hObjectParent = device;
    p.hObjectNew = mc__rm_new_handle();
    p.hClass = hclass;
    p.pAllocParms = (NvP64)(uintptr_t)&vp;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_ALLOC, NVOS64_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_alloc_vaspace(flags=0x%x) failed: r=%ld status=0x%x", flags, r,
                     p.status);
        return mcl_ioctl_status(r, &p.status);
    }

    *out_handle = p.hObjectNew;
    return NV_OK;
}

/*
 * Allocate the RM client root (NV01_ROOT), letting RM choose the handle.
 *
 * Client handles are server-wide, not per process: a fixed handle collides
 * with another process's client that picked the same one.  Passing 0 makes
 * RM generate a free one
 * (_serverCreateEntryAndLockForNewClient in rs_server.c), which it writes
 * back to hObjectNew and to NV0000_ALLOC_PARAMETERS.hClient
 * (rmclientConstruct in client.c).
 */
NV_STATUS mc__rm_alloc_root(int ctl_fd, NvHandle *out_client) {
    NV0000_ALLOC_PARAMETERS ap = {};
    NVOS64_PARAMETERS p = {};
    long r;

    p.hClass = NV01_ROOT;
    p.pAllocParms = (NvP64)(uintptr_t)&ap;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_ALLOC, NVOS64_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_ERROR_LOG("NV01_ROOT alloc failed: syscall=%ld status=0x%x", r, p.status);
        return mcl_ioctl_status(r, &p.status);
    }

    if (p.hObjectNew == 0 || p.hObjectNew != ap.hClient) {
        MC_ERROR_LOG("NV01_ROOT alloc returned client 0x%x / 0x%x", p.hObjectNew, ap.hClient);
        return NV_ERR_INVALID_STATE;
    }

    *out_client = p.hObjectNew;
    return NV_OK;
}
