/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 The libmc authors
 * SPDX-License-Identifier: MIT
 *
 * mc_mcl_demo — the raw tier and interop against a real driver.
 *
 *   1. An ioctl hook installed before mc_init_ex sees libmc's own bring-up.
 *   2. mc_interop_* hands back the context's fds and RM handles.
 *   3. A session adopting the context's client allocates vidmem under the
 *      context's device with a handle RM picks, issues a control on the
 *      context's subdevice, and frees what it made; closing the session
 *      leaves the context working (an H2D/D2H round trip still verifies).
 *   4. A session of its own opens, allocates a device and closes.  RM
 *      refuses NV01_DEVICE_0 (NV_ERR_INSUFFICIENT_PERMISSIONS) unless the
 *      process holds that GPU's /dev/nvidia<N> open, so the demo opens it.
 *
 * Usage: mc_mcl_demo [--device N]
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MCL_ENABLE_UNSTABLE_API 1
#include <mc/mc.h>
#include <mc/mc_interop.h>
#include <mc/mcl.h>

#include "nvos.h"
#include "class/cl0040.h" /* NV01_MEMORY_LOCAL_USER */
#include "class/cl0080.h" /* NV01_DEVICE_0 */
#include "ctrl/ctrl2080/ctrl2080gpu.h"

#include "mc_test_helpers.h"

static int fails;

#define CHECK(cond)                                                   \
  do                                                                  \
  {                                                                   \
    if (!(cond))                                                      \
    {                                                                 \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      fails++;                                                        \
    }                                                                 \
  } while (0)

static void count_ioctls(void *user, mcl_ioctl_phase_t phase, int fd,
                         unsigned long request, void *arg, int result)
{
  (void)fd, (void)request, (void)arg, (void)result;
  if (phase == MCL_IOCTL_POST)
    (*(int *)user)++;
}

static void adopted_session(mc_ctx_t *ctx)
{
  NvHandle client = mc_interop_rm_handle(ctx, MC_INTEROP_RM_CLIENT);
  NvHandle device = mc_interop_rm_handle(ctx, MC_INTEROP_RM_DEVICE);
  NvHandle subdev = mc_interop_rm_handle(ctx, MC_INTEROP_RM_SUBDEVICE);
  NV2080_CTRL_GPU_GET_NAME_STRING_PARAMS name = {
    .gpuNameStringFlags = NV2080_CTRL_GPU_GET_NAME_STRING_FLAGS_TYPE_ASCII
  };
  NV_MEMORY_ALLOCATION_PARAMS mp = {};
  mcl_session_t              *s  = NULL;
  NvHandle                    h  = 0;
  NV_STATUS                   st;

  st = mcl_session_adopt(mc_interop_fd(ctx, MC_INTEROP_FD_CTL), client, &s);
  CHECK(st == NV_OK);
  if (st != NV_OK)
    return;

  st = mcl_rm_control(s, subdev, NV2080_CTRL_CMD_GPU_GET_NAME_STRING, &name,
                      sizeof(name));
  CHECK(st == NV_OK);
  if (st == NV_OK)
    printf("adopted client 0x%x: GPU \"%s\"\n", client,
           (const char *)name.gpuNameString.ascii);

  mp.owner = client;
  mp.type  = NVOS32_TYPE_IMAGE;
  mp.attr  = DRF_DEF(OS32, _ATTR, _LOCATION, _VIDMEM);
  mp.size  = 2u << 20;
  st       = mcl_rm_alloc(s, device, NV01_MEMORY_LOCAL_USER, &mp, &h);
  CHECK(st == NV_OK);
  if (st == NV_OK)
  {
    printf("vidmem in the context's client: handle 0x%x (RM-picked)\n", h);
    CHECK(h != 0 && h != client && h != device && h != subdev);
    CHECK(mcl_rm_free(s, device, h) == NV_OK);
  }
  else
    fprintf(stderr, "vidmem alloc status 0x%x\n", st);

  mcl_session_close(s);
}

static void own_session(int device_index)
{
  NV0080_ALLOC_PARAMETERS ap = { .deviceId = (NvU32)device_index };
  mcl_session_t          *s  = NULL;
  NvHandle                h  = 0;
  NV_STATUS               st;
  char                    path[32];
  int                     dev_fd;

  snprintf(path, sizeof(path), "/dev/nvidia%d", device_index);
  dev_fd = open(path, O_RDWR | O_CLOEXEC);
  CHECK(dev_fd >= 0);
  st = mcl_session_open(&s);
  CHECK(st == NV_OK);
  if (st != NV_OK)
  {
    if (dev_fd >= 0)
      close(dev_fd);
    return;
  }
  CHECK(mcl_session_client(s) != 0 && mcl_session_ctl_fd(s) >= 0);

  st = mcl_rm_alloc(s, mcl_session_client(s), NV01_DEVICE_0, &ap, &h);
  CHECK(st == NV_OK);
  if (st == NV_OK)
  {
    printf("own session: client 0x%x, device 0x%x\n", mcl_session_client(s), h);
    CHECK(mcl_rm_free(s, mcl_session_client(s), h) == NV_OK);
  }
  mcl_session_close(s);
  if (dev_fd >= 0)
    close(dev_fd);
}

int main(int argc, char **argv)
{
  mc_init_params_t ip     = { .features = 0, .device = 0 };
  mc_ctx_t        *ctx    = NULL;
  int              ioctls = 0;
  uint8_t          uuid[16];
  enum
  {
    N = 1024
  };
  uint32_t *host, *dev;

  if (mc_test_extract_device(argc, argv, &ip.device) < 0)
    return 2;

  mcl_set_ioctl_hook(count_ioctls, &ioctls);
  if (mc_init_ex(&ctx, &ip) != MC_OK)
  {
    fprintf(stderr, "mc_init_ex failed\n");
    return 1;
  }
  mcl_set_ioctl_hook(NULL, NULL);
  printf("hook saw %d ioctls during mc_init_ex\n", ioctls);
  CHECK(ioctls > 0);

  CHECK(mc_interop_fd(ctx, MC_INTEROP_FD_CTL) >= 0);
  CHECK(mc_interop_fd(ctx, MC_INTEROP_FD_DEV) >= 0);
  CHECK(mc_interop_rm_handle(ctx, MC_INTEROP_RM_CLIENT) != 0);
  CHECK(mc_interop_rm_handle(ctx, MC_INTEROP_RM_DEVICE) != 0);
  CHECK(mc_interop_rm_handle(ctx, MC_INTEROP_RM_SUBDEVICE) != 0);
  CHECK(mc_interop_rm_vaspace(ctx, MC_VAS_UVM) != 0);
  CHECK(mc_interop_gpu_uuid(ctx, uuid) == MC_OK);

  adopted_session(ctx);

  host = mc_malloc_host(ctx, N * 4, MC_VAS_UVM);
  dev  = mc_malloc_device(ctx, N * 4, MC_VAS_UVM);
  CHECK(host != NULL && dev != NULL);
  if (host != NULL && dev != NULL)
  {
    mc_test_seed_pattern(host, N, 0x5eed0000u);
    CHECK(mc_memcpy(ctx, dev, host, N * 4, MC_XFER_HOST) == MC_OK);
    memset(host, 0, N * 4);
    CHECK(mc_memcpy(ctx, host, dev, N * 4, MC_XFER_HOST) == MC_OK);
    CHECK(mc_test_verify_pattern(host, N, 0x5eed0000u, NULL));
  }
  if (host)
    mc_free(ctx, host);
  if (dev)
    mc_free(ctx, dev);
  mc_fini(ctx);

  own_session(ip.device);

  printf("%s\n", fails ? "FAIL" : "PASS");
  return fails != 0;
}
