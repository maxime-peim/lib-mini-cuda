/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/mcl.c — the public raw tier (mc/include/mc/mcl.h): the ioctl choke
 * point and its hook, sessions, and raw RM alloc/free/control on top of the
 * same driver/rm.c wrappers libmc uses.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "internal/rm.h"
#include "internal/types.h" /* MC_CONTROL_DEV_PATH */

#define MCL_ENABLE_UNSTABLE_API 1
#include <mc/mcl.h>

struct mcl_session
{
  int      ctl_fd;
  NvHandle h_client;
  bool     owned; /* opened here: close frees the client and the fd */
};

static mcl_ioctl_hook_t g_hook;
static void            *g_hook_user;

MC_API int mcl_ioctl(int fd, unsigned long request, void *arg)
{
  int r, saved;

  if (g_hook)
    g_hook(g_hook_user, MCL_IOCTL_PRE, fd, request, arg, 0);
  r = ioctl(fd, request, arg);
  if (g_hook)
  {
    saved = errno;
    g_hook(g_hook_user, MCL_IOCTL_POST, fd, request, arg, r);
    errno = saved;
  }
  return r;
}

MC_API void mcl_set_ioctl_hook(mcl_ioctl_hook_t hook, void *user)
{
  g_hook      = hook;
  g_hook_user = user;
}

static NV_STATUS session_new(int ctl_fd, NvHandle h_client, bool owned,
                             mcl_session_t **out)
{
  mcl_session_t *s = malloc(sizeof(*s));

  if (s == NULL)
    return NV_ERR_NO_MEMORY;
  s->ctl_fd   = ctl_fd;
  s->h_client = h_client;
  s->owned    = owned;
  *out        = s;
  return NV_OK;
}

MC_API NV_STATUS mcl_session_open(mcl_session_t **out)
{
  mc_rm_version_result_t v;
  NvHandle               h_client = 0;
  NV_STATUS              st;
  int                    fd;

  if (out == NULL)
    return NV_ERR_INVALID_ARGUMENT;
  fd = open(MC_CONTROL_DEV_PATH, O_RDWR | O_CLOEXEC);
  if (fd < 0)
    return NV_ERR_OPERATING_SYSTEM;

  v = rm_check_driver_version(fd, MC_NVIDIA_DRIVER_VERSION, NULL, 0);
  if (v != MC_RM_VERSION_OK)
  {
    close(fd);
    return v == MC_RM_VERSION_MISMATCH ? NV_ERR_NOT_SUPPORTED
                                       : NV_ERR_OPERATING_SYSTEM;
  }
  st = rm_alloc_root(fd, &h_client);
  if (st == NV_OK)
    st = session_new(fd, h_client, true, out);
  if (st != NV_OK)
  {
    if (h_client != 0)
      rm_free_handle(fd, h_client, h_client, h_client, "h_client");
    close(fd);
  }
  return st;
}

MC_API NV_STATUS mcl_session_adopt(int ctl_fd, NvHandle h_client,
                                   mcl_session_t **out)
{
  if (out == NULL || ctl_fd < 0 || h_client == 0)
    return NV_ERR_INVALID_ARGUMENT;
  return session_new(ctl_fd, h_client, false, out);
}

MC_API void mcl_session_close(mcl_session_t *s)
{
  if (s == NULL)
    return;
  if (s->owned)
  {
    rm_free_handle(s->ctl_fd, s->h_client, s->h_client, s->h_client,
                   "h_client");
    close(s->ctl_fd);
  }
  free(s);
}

MC_API int mcl_session_ctl_fd(const mcl_session_t *s)
{
  return s->ctl_fd;
}

MC_API NvHandle mcl_session_client(const mcl_session_t *s)
{
  return s->h_client;
}

MC_API NV_STATUS mcl_rm_alloc(mcl_session_t *s, NvHandle parent, NvU32 hclass,
                              void *params, NvHandle *inout_handle)
{
  if (s == NULL || inout_handle == NULL)
    return NV_ERR_INVALID_ARGUMENT;
  return rm_alloc_as(s->ctl_fd, s->h_client, parent, hclass, params,
                     *inout_handle, inout_handle);
}

MC_API NV_STATUS mcl_rm_free(mcl_session_t *s, NvHandle parent, NvHandle handle)
{
  if (s == NULL)
    return NV_ERR_INVALID_ARGUMENT;
  return rm_free_handle(s->ctl_fd, s->h_client, parent, handle, "mcl");
}

MC_API NV_STATUS mcl_rm_control(mcl_session_t *s, NvHandle object, NvU32 cmd,
                                void *params, NvU32 params_size)
{
  if (s == NULL)
    return NV_ERR_INVALID_ARGUMENT;
  return rm_control(s->ctl_fd, s->h_client, object, cmd, params, params_size);
}
