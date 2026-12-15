/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/mcl.c — the public raw tier (mc/include/mc/mcl.h): the ioctl choke
 * point and its hook, sessions, and raw RM alloc/free/control on top of the
 * same driver/rm.c wrappers libmc uses.
 */
#include "base/log.h"
#include "driver/devnode.h"
#include "driver/rm.h"
#include "driver/uvm.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define MCL_ENABLE_UNSTABLE_API 1
#include <mc/mcl.h>

struct mcl_session {
    int ctl_fd;
    NvHandle h_client;
    bool owned; /* opened here: close frees the client and the fd */
};

static mcl_ioctl_hook_t g_hook;
static void *g_hook_user;

MC_API int mcl_ioctl(int fd, unsigned long request, void *arg) {
    int r;
    int saved;

    if (g_hook) {
        g_hook(g_hook_user, MCL_IOCTL_PRE, fd, request, arg, 0);
    }

    r = ioctl(fd, request, arg);
    if (g_hook) {
        saved = errno;
        g_hook(g_hook_user, MCL_IOCTL_POST, fd, request, arg, r);
        errno = saved;
    }

    return r;
}

MC_API void mcl_set_ioctl_hook(mcl_ioctl_hook_t hook, void *user) {
    g_hook = hook;
    g_hook_user = user;
}

/* The caller's driver structs have its headers' layout; ours must match. */
static NV_STATUS check_headers(const char *headers) {
    if (headers != nullptr && strcmp(headers, MC_NVIDIA_DRIVER_VERSION) == 0) {
        return NV_OK;
    }

    MC_ERROR_LOG("mcl: caller built against driver headers %s, libmc against %s",
                 headers != nullptr ? headers : "(none)", MC_NVIDIA_DRIVER_VERSION);
    return NV_ERR_NOT_SUPPORTED;
}

static NV_STATUS session_new(int ctl_fd, NvHandle h_client, bool owned, mcl_session_t **out) {
    mcl_session_t *s = malloc(sizeof(*s));

    if (s == nullptr) {
        return NV_ERR_NO_MEMORY;
    }

    s->ctl_fd = ctl_fd;
    s->h_client = h_client;
    s->owned = owned;
    *out = s;
    return NV_OK;
}

MC_API NV_STATUS mcl_session_open_v(const char *headers, mcl_session_t **out) {
    mc_rm_version_result_t v;
    NvHandle h_client = 0;
    NV_STATUS st;
    int fd;

    if (out == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    st = check_headers(headers);
    if (st != NV_OK) {
        return st;
    }

    fd = open(MC_CONTROL_DEV_PATH, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return NV_ERR_OPERATING_SYSTEM;
    }

    v = mc__rm_check_driver_version(fd, MC_NVIDIA_DRIVER_VERSION, nullptr, 0);
    if (v != MC_RM_VERSION_OK) {
        close(fd);
        return v == MC_RM_VERSION_MISMATCH ? NV_ERR_NOT_SUPPORTED : NV_ERR_OPERATING_SYSTEM;
    }

    st = mc__rm_alloc_root(fd, &h_client);
    if (st == NV_OK) {
        st = session_new(fd, h_client, true, out);
    }

    if (st != NV_OK) {
        if (h_client != 0) {
            mc__rm_free_handle(fd, h_client, h_client, h_client, "h_client");
        }

        close(fd);
    }

    return st;
}

MC_API NV_STATUS mcl_session_adopt_v(const char *headers, int ctl_fd, NvHandle h_client,
                                     mcl_session_t **out) {
    NV_STATUS st;

    if (out == nullptr || ctl_fd < 0 || h_client == 0) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    st = check_headers(headers);
    if (st != NV_OK) {
        return st;
    }

    return session_new(ctl_fd, h_client, false, out);
}

MC_API void mcl_session_close(mcl_session_t *s) {
    if (s == nullptr) {
        return;
    }

    if (s->owned) {
        mc__rm_free_handle(s->ctl_fd, s->h_client, s->h_client, s->h_client, "h_client");
        close(s->ctl_fd);
    }

    free(s);
}

MC_API int mcl_session_ctl_fd(const mcl_session_t *s) {
    return s != nullptr ? s->ctl_fd : -1;
}

MC_API NvHandle mcl_session_client(const mcl_session_t *s) {
    return s != nullptr ? s->h_client : 0;
}

MC_API NV_STATUS mcl_rm_alloc(mcl_session_t *s, NvHandle parent, NvU32 hclass, void *params,
                              NvHandle *inout_handle) {
    if (s == nullptr || inout_handle == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    return mc__rm_alloc_with_handle(s->ctl_fd, s->h_client, parent, hclass, params, *inout_handle,
                                    inout_handle);
}

MC_API NV_STATUS mcl_rm_free(mcl_session_t *s, NvHandle parent, NvHandle handle) {
    if (s == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    return mc__rm_free_handle(s->ctl_fd, s->h_client, parent, handle, "mcl");
}

MC_API NV_STATUS mcl_rm_control(mcl_session_t *s, NvHandle object, NvU32 cmd, void *params,
                                NvU32 params_size) {
    if (s == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    return mc__rm_control(s->ctl_fd, s->h_client, object, cmd, params, params_size);
}

static void gpu_path(int gpu, char path[MC_DEV_PATH_MAX]) {
    snprintf(path, MC_DEV_PATH_MAX, MC_DEVICE_DEV_PATH_FMT, gpu);
}

MC_API NV_STATUS mcl_rm_alloc_memory(mcl_session_t *s, int gpu, NVOS02_PARAMETERS *p,
                                     int *out_mmap_fd) {
    char path[MC_DEV_PATH_MAX];

    if (s == nullptr || p == nullptr || gpu < 0) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    gpu_path(gpu, path);
    p->hRoot = s->h_client;
    return mc__rm_alloc_memory(s->ctl_fd, path, p, out_mmap_fd);
}

MC_API NV_STATUS mcl_rm_map_memory(mcl_session_t *s, int gpu, NvHandle device, NvHandle memory,
                                   NvU64 offset, NvU64 length, NvU32 flags, void *want_va,
                                   void **out_cpu, NvP64 *out_rm_address) {
    char path[MC_DEV_PATH_MAX];

    if (s == nullptr || out_cpu == nullptr || gpu < MCL_MAP_SYSMEM || length == 0) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    if (gpu == MCL_MAP_SYSMEM) {
        snprintf(path, sizeof(path), "%s", MC_CONTROL_DEV_PATH);
    } else {
        gpu_path(gpu, path);
    }

    return mc__rm_map_memory_at_ex(s->ctl_fd, path, s->h_client, device, memory, offset, length,
                                   flags, want_va, out_cpu, out_rm_address);
}

MC_API NV_STATUS mcl_rm_unmap_memory(mcl_session_t *s, NvHandle device, NvHandle memory,
                                     NvP64 rm_address, void *cpu, NvU64 length) {
    NV_STATUS st;

    if (s == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    st = mc__rm_unmap_memory(s->ctl_fd, s->h_client, device, memory, rm_address);
    if (cpu != nullptr && munmap(cpu, length) != 0 && st == NV_OK) {
        st = NV_ERR_OPERATING_SYSTEM;
    }

    return st;
}

MC_API NV_STATUS mcl_uvm_open_v(const char *headers, int *out_uvm_fd, int *out_mm_fd) {
    NV_STATUS st;

    if (out_uvm_fd == nullptr || out_mm_fd == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    st = check_headers(headers);
    if (st != NV_OK) {
        return st;
    }

    return mc__uvm_open(out_uvm_fd, out_mm_fd);
}

MC_API NV_STATUS mcl_uvm_unmap_external(int uvm_fd, const NvU8 gpu_uuid[16], NvU64 base,
                                        NvU64 length) {
    if (gpu_uuid == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    return mc__uvm_unmap_buffer(uvm_fd, gpu_uuid, base, length, "mcl");
}

MC_API NV_STATUS mcl_uvm_map_external(int uvm_fd, const NvU8 gpu_uuid[16], NvU64 base, NvU64 length,
                                      NvU64 offset, int rm_fd, NvHandle client, NvHandle memory) {
    if (gpu_uuid == nullptr) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    return mc__uvm_map_external_allocation_at(uvm_fd, rm_fd, client, gpu_uuid, memory, base, length,
                                              offset, "mcl");
}
