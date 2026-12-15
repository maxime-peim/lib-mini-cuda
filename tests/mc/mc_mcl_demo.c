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
 *      context's subdevice, and frees what it made.
 *   4. In the same session, NVOS02 system memory: allocate it, write it
 *      through its mmap fd, then CPU-map it, unmap and map it again with
 *      mcl_rm_map_memory, reading the same bytes each time.
 *   5. A UVM remap on the context's own UVM fd: a device buffer libmc
 *      mapped is unmapped and its GPU VA pointed at a vidmem object made
 *      in step 3's way.  Copies through libmc then reach the new memory
 *      (the old contents are gone, a new pattern round-trips), and survive
 *      a second unmap/map cycle.  libmc frees its buffer as usual after.
 *   6. A session of its own opens, allocates a device and closes.  RM
 *      refuses NV01_DEVICE_0 (NV_ERR_INSUFFICIENT_PERMISSIONS) unless the
 *      process holds that GPU's /dev/nvidia<N> open, so the demo opens it.
 *
 * Usage: mc_mcl_demo [--device N]
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define MCL_ENABLE_UNSTABLE_API 1
#include "mc_test_helpers.h"

#include <mc/mc.h>
#include <mc/mc_interop.h>
#include <mc/mcl.h>

#include <class/cl003e.h> /* NV01_MEMORY_SYSTEM */
#include <class/cl0040.h> /* NV01_MEMORY_LOCAL_USER */
#include <class/cl0080.h> /* NV01_DEVICE_0 */
#include <ctrl/ctrl2080/ctrl2080gpu.h>
#include <nvos.h>

/* The context's interop handles and fds.  Each reads as 0 or -1 for one the
 * context does not have, and the demos check that value. */
static uint32_t interop_rm_handle(mc_ctx_t *ctx, mc_interop_rm_t which) {
    uint32_t h = 0;

    (void)mc_interop_rm_handle(ctx, which, &h);
    return h;
}

static uint32_t interop_rm_vaspace(mc_ctx_t *ctx) {
    uint32_t h = 0;

    (void)mc_interop_rm_vaspace(ctx, &h);
    return h;
}

static int interop_fd(mc_ctx_t *ctx, mc_interop_fd_t which) {
    int fd = -1;

    (void)mc_interop_fd(ctx, which, &fd);
    return fd;
}

static int fails;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            fails++;                                                                               \
        }                                                                                          \
    } while (0)

static void count_ioctls(void *user, mcl_ioctl_phase_t phase, int fd, unsigned long request,
                         void *arg, int result) {
    (void)fd, (void)request, (void)arg, (void)result;
    if (phase == MCL_IOCTL_POST) {
        (*(int *)user)++;
    }
}

static NvHandle alloc_vidmem(mcl_session_t *s, NvHandle device, NvU64 size) {
    NV_MEMORY_ALLOCATION_PARAMS mp = {};
    NvHandle h = 0;
    NV_STATUS st;

    mp.owner = mcl_session_client(s);
    mp.type = NVOS32_TYPE_IMAGE;
    mp.attr = DRF_DEF(OS32, _ATTR, _LOCATION, _VIDMEM) |
              DRF_DEF(OS32, _ATTR, _PHYSICALITY, _ALLOW_NONCONTIGUOUS);
    mp.size = size;
    st = mcl_rm_alloc(s, device, NV01_MEMORY_LOCAL_USER, &mp, &h);
    if (st != NV_OK) {
        fprintf(stderr, "vidmem alloc status 0x%x\n", st);
    }

    return st == NV_OK ? h : 0;
}

static mcl_session_t *adopted_session(mc_ctx_t *ctx) {
    NvHandle client = interop_rm_handle(ctx, MC_INTEROP_RM_CLIENT);
    NvHandle device = interop_rm_handle(ctx, MC_INTEROP_RM_DEVICE);
    NvHandle subdev = interop_rm_handle(ctx, MC_INTEROP_RM_SUBDEVICE);
    NV2080_CTRL_GPU_GET_NAME_STRING_PARAMS name = {
        .gpuNameStringFlags = NV2080_CTRL_GPU_GET_NAME_STRING_FLAGS_TYPE_ASCII};
    mcl_session_t *s = nullptr;
    NvHandle h;
    NV_STATUS st;

    st = mcl_session_adopt(interop_fd(ctx, MC_INTEROP_FD_CTL), client, &s);
    CHECK(st == NV_OK);
    if (st != NV_OK) {
        return nullptr;
    }

    st = mcl_rm_control(s, subdev, NV2080_CTRL_CMD_GPU_GET_NAME_STRING, &name, sizeof(name));
    CHECK(st == NV_OK);
    if (st == NV_OK) {
        printf("adopted client 0x%x: GPU \"%s\"\n", client, (const char *)name.gpuNameString.ascii);
    }

    h = alloc_vidmem(s, device, 2u << 20);
    CHECK(h != 0);
    if (h != 0) {
        printf("vidmem in the context's client: handle 0x%x (RM-picked)\n", h);
        CHECK(h != client && h != device && h != subdev);
        CHECK(mcl_rm_free(s, device, h) == NV_OK);
    }

    return s;
}

static void sysmem_map_cycle(mcl_session_t *s, int gpu, NvHandle device) {
    const NvU64 size = 64u << 10;
    NVOS02_PARAMETERS p = {};
    NvP64 rm_address;
    uint32_t *cpu;
    void *map;
    int fd = -1;
    int i;

    p.hObjectParent = device;
    p.hClass = NV01_MEMORY_SYSTEM;
    p.flags = DRF_DEF(OS02, _FLAGS, _PHYSICALITY, _NONCONTIGUOUS) |
              DRF_DEF(OS02, _FLAGS, _COHERENCY, _CACHED);
    p.limit = size - 1;
    CHECK(mcl_rm_alloc_memory(s, gpu, &p, &fd) == NV_OK);
    if (fd < 0) {
        return;
    }

    printf("NVOS02 sysmem: handle 0x%x\n", p.hObjectNew);

    cpu = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    CHECK(cpu != MAP_FAILED);
    if (cpu != MAP_FAILED) {
        mc_test_seed_pattern(cpu, size / 4, 0xa110c000u);
        munmap(cpu, size);
    }

    for (i = 0; i < 2; i++) {
        map = nullptr;
        CHECK(mcl_rm_map_memory(s, MCL_MAP_SYSMEM, device, p.hObjectNew, 0, size, 0, nullptr, &map,
                                &rm_address) == NV_OK);
        if (map == nullptr) {
            break;
        }

        CHECK(mc_test_verify_pattern(map, size / 4, 0xa110c000u, nullptr));
        CHECK(mcl_rm_unmap_memory(s, device, p.hObjectNew, rm_address, map, size) == NV_OK);
    }

    if (i == 2) {
        printf("NVOS02 sysmem: mapped, unmapped and mapped again\n");
    }

    /* A map whose mmap fails (want_va not page-aligned) must not leave RM's
     * mapping behind: the free below has to succeed. */
    map = nullptr;
    CHECK(mcl_rm_map_memory(s, MCL_MAP_SYSMEM, device, p.hObjectNew, 0, size, 0, (void *)0x1001,
                            &map, &rm_address) == NV_ERR_OPERATING_SYSTEM);
    CHECK(mcl_rm_free(s, device, p.hObjectNew) == NV_OK);
}

/* Copy `pattern` to `dev` through libmc, or read `dev` back into `host`. */
static int h2d(mc_ctx_t *ctx, uint32_t *dev, uint32_t *host, size_t n, uint32_t pattern) {
    mc_test_seed_pattern(host, n / 4, pattern);
    return mc_memcpy(ctx, dev, host, n) == MC_OK;
}

static int d2h_is(mc_ctx_t *ctx, uint32_t *host, uint32_t *dev, size_t n, uint32_t pattern) {
    memset(host, 0, n);
    if (mc_memcpy(ctx, host, dev, n) != MC_OK) {
        return -1;
    }

    return mc_test_verify_pattern(host, n / 4, pattern, nullptr);
}

static void uvm_remap(mc_ctx_t *ctx, mcl_session_t *s) {
    const size_t n = 2u << 20;
    NvHandle device = interop_rm_handle(ctx, MC_INTEROP_RM_DEVICE);
    int uvm_fd = interop_fd(ctx, MC_INTEROP_FD_UVM);
    int rm_fd = interop_fd(ctx, MC_INTEROP_FD_DEV);
    uint8_t uuid[16];
    uint32_t *host = nullptr;
    CHECK(mc_malloc_host(ctx, n, (void **)&host) == MC_OK);
    uint32_t *dev = nullptr;
    CHECK(mc_malloc_device(ctx, n, (void **)&dev) == MC_OK);
    NvHandle other = alloc_vidmem(s, device, n);
    NvU64 va = (NvU64)(uintptr_t)dev;
    int i;
    int fails0 = fails;

    CHECK(host != nullptr && dev != nullptr && other != 0);
    CHECK(mc_interop_gpu_uuid(ctx, uuid) == MC_OK);
    if (host == nullptr || dev == nullptr || other == 0) {
        goto out;
    }

    CHECK(h2d(ctx, dev, host, n, 0x01d00000u));
    CHECK(d2h_is(ctx, host, dev, n, 0x01d00000u) == 1);

    for (i = 0; i < 2; i++) {
        CHECK(mcl_uvm_unmap_external(uvm_fd, uuid, va, n) == NV_OK);
        CHECK(mcl_uvm_map_external(uvm_fd, uuid, va, n, 0, rm_fd, mcl_session_client(s), other) ==
              NV_OK);
        if (i == 0) {
            /* The VA now reaches `other`: libmc's bytes are not there. */
            CHECK(d2h_is(ctx, host, dev, n, 0x01d00000u) == 0);
            CHECK(h2d(ctx, dev, host, n, 0x0de00000u));
        }

        CHECK(d2h_is(ctx, host, dev, n, 0x0de00000u) == 1);
    }

    if (fails == fails0) {
        printf("UVM remap: VA 0x%llx moved to handle 0x%x, twice\n", (unsigned long long)va, other);
    }

out:
    if (host) {
        MC_TEST_MUST(mc_free(ctx, host));
    }

    if (dev) {
        MC_TEST_MUST(mc_free(ctx, dev)); /* unmaps whatever is at the VA, frees libmc's memory */
    }

    if (other) {
        CHECK(mcl_rm_free(s, device, other) == NV_OK);
    }
}

static void own_session(int device_index) {
    NV0080_ALLOC_PARAMETERS ap = {.deviceId = (NvU32)device_index};
    mcl_session_t *s = nullptr;
    NvHandle h = 0;
    NV_STATUS st;
    char path[32];
    int dev_fd;

    snprintf(path, sizeof(path), "/dev/nvidia%d", device_index);
    dev_fd = open(path, O_RDWR | O_CLOEXEC);
    CHECK(dev_fd >= 0);
    st = mcl_session_open(&s);
    CHECK(st == NV_OK);
    if (st != NV_OK) {
        if (dev_fd >= 0) {
            close(dev_fd);
        }

        return;
    }

    CHECK(mcl_session_client(s) != 0 && mcl_session_ctl_fd(s) >= 0);

    st = mcl_rm_alloc(s, mcl_session_client(s), NV01_DEVICE_0, &ap, &h);
    CHECK(st == NV_OK);
    if (st == NV_OK) {
        printf("own session: client 0x%x, device 0x%x\n", mcl_session_client(s), h);
        CHECK(mcl_rm_free(s, mcl_session_client(s), h) == NV_OK);
    }

    mcl_session_close(s);
    if (dev_fd >= 0) {
        close(dev_fd);
    }
}

int main(int argc, char **argv) {
    mc_init_params_t ip = {.size = sizeof(mc_init_params_t), .features = 0, .device = 0};
    mc_ctx_t *ctx = nullptr;
    int ioctls = 0;
    uint8_t uuid[16];

    enum {
        N = 1024
    };

    uint32_t *host;
    uint32_t *dev;
    mcl_session_t *s;

    if (mc_test_extract_device(argc, argv, &ip.device) < 0) {
        return 2;
    }

    mcl_set_ioctl_hook(count_ioctls, &ioctls);
    if (mc_init_ex(&ctx, &ip) != MC_OK) {
        fprintf(stderr, "mc_init_ex failed\n");
        return 1;
    }

    mcl_set_ioctl_hook(nullptr, nullptr);
    printf("hook saw %d ioctls during mc_init_ex\n", ioctls);
    CHECK(ioctls > 0);

    CHECK(interop_fd(ctx, MC_INTEROP_FD_CTL) >= 0);
    CHECK(interop_fd(ctx, MC_INTEROP_FD_DEV) >= 0);
    CHECK(interop_rm_handle(ctx, MC_INTEROP_RM_CLIENT) != 0);
    CHECK(interop_rm_handle(ctx, MC_INTEROP_RM_DEVICE) != 0);
    CHECK(interop_rm_handle(ctx, MC_INTEROP_RM_SUBDEVICE) != 0);
    CHECK(interop_rm_vaspace(ctx) != 0);
    CHECK(mc_interop_gpu_uuid(ctx, uuid) == MC_OK);

    s = adopted_session(ctx);
    if (s != nullptr) {
        sysmem_map_cycle(s, ip.device, interop_rm_handle(ctx, MC_INTEROP_RM_DEVICE));
        uvm_remap(ctx, s);
    }

    CHECK(mc_malloc_host(ctx, N * 4, (void **)&host) == MC_OK);
    CHECK(mc_malloc_device(ctx, N * 4, (void **)&dev) == MC_OK);
    CHECK(host != nullptr && dev != nullptr);
    if (host != nullptr && dev != nullptr) {
        mc_test_seed_pattern(host, N, 0x5eed0000u);
        CHECK(mc_memcpy(ctx, dev, host, N * 4) == MC_OK);
        memset(host, 0, N * 4);
        CHECK(mc_memcpy(ctx, host, dev, N * 4) == MC_OK);
        CHECK(mc_test_verify_pattern(host, N, 0x5eed0000u, nullptr));
    }

    if (host) {
        MC_TEST_MUST(mc_free(ctx, host));
    }

    if (dev) {
        MC_TEST_MUST(mc_free(ctx, dev));
    }

    mcl_session_close(s);
    MC_TEST_MUST(mc_fini(ctx));

    own_session(ip.device);

    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
