/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_host_register_test — registrations share the UVM range of a page they
 * both touch, as libcuda's did on an A2 (probes/memory/mem_host,
 * cuMemHostRegister/shared-page): the second makes no range, and the range
 * goes with the last registration.  No GPU: RM and UVM are faked.
 */

#include "channel/channel.h"
#include "context/context.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/process.h"
#include "memory/alloc.h"

#include <mc/mc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static NvU64 created[8];
static int n_created;
static NvU64 freed[8];
static int n_freed;
static NvHandle next_handle = 0x100;
/* What the faked RM refuses a registration with; NV_OK accepts it. */
static NV_STATUS rm_refuses = NV_OK;
static int n_io_calls;

NV_STATUS __wrap_mc__rm_alloc_os_descriptor_at(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                               NvU64 size, NvHandle *out_handle);
NV_STATUS __wrap_mc__rm_alloc_os_descriptor_io_at(int dev_fd, NvHandle root, NvHandle device,
                                                  NvU64 va, NvU64 size, NvHandle *out_handle);
NV_STATUS __wrap_mc__uvm_map_buffer_range_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                             const NvU8 inst_uuid[NV_UUID_LEN], NvHandle h_memory,
                                             NvU64 base, NvU64 size, NvU64 offset,
                                             const char *label);
NV_STATUS __wrap_mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label);
NV_STATUS __wrap_mc__rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent,
                                    NvHandle h_target, const char *label);

NV_STATUS __wrap_mc__rm_alloc_os_descriptor_at(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                               NvU64 size, NvHandle *out_handle) {
    (void)dev_fd;
    (void)root;
    (void)device;
    (void)va;
    (void)size;
    if (rm_refuses != NV_OK) {
        return rm_refuses;
    }

    *out_handle = next_handle++;
    return NV_OK;
}

/* The IOMEMORY call: RM refuses ordinary memory with NV_ERR_INVALID_FLAGS. */
NV_STATUS __wrap_mc__rm_alloc_os_descriptor_io_at(int dev_fd, NvHandle root, NvHandle device,
                                                  NvU64 va, NvU64 size, NvHandle *out_handle) {
    (void)dev_fd;
    (void)root;
    (void)device;
    (void)va;
    (void)size;
    (void)out_handle;
    n_io_calls++;
    return NV_ERR_INVALID_FLAGS;
}

NV_STATUS __wrap_mc__uvm_map_buffer_range_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                             const NvU8 inst_uuid[NV_UUID_LEN], NvHandle h_memory,
                                             NvU64 base, NvU64 size, NvU64 offset,
                                             const char *label) {
    (void)uvm_fd;
    (void)dev_fd;
    (void)h_client;
    (void)inst_uuid;
    (void)h_memory;
    (void)size;
    (void)offset;
    (void)label;
    created[n_created++] = base;
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label) {
    (void)uvm_fd;
    (void)label;
    freed[n_freed++] = base;
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent,
                                    NvHandle h_target, const char *label) {
    (void)ctl_fd;
    (void)h_root;
    (void)h_parent;
    (void)h_target;
    (void)label;
    return NV_OK;
}

int main(void) {
    mc__process_ready(); /* the contexts below are built by hand */
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    char *buf = aligned_alloc(4096, 4 * 4096);
    NvU64 page = (NvU64)(uintptr_t)buf;

    ctx->uvm_fd = 3;

    EXPECT(mc_host_register(ctx, buf + 100, 8192, 0) == MC_OK);
    EXPECT(n_created == 3);
    EXPECT(created[0] == page && created[1] == page + 4096 && created[2] == page + 8192);

    EXPECT(mc_host_register(ctx, buf + 100 + 8192, 1000, 0) == MC_OK);
    EXPECT(n_created == 3);

    EXPECT(mc_host_unregister(ctx, buf + 100) == MC_OK);
    EXPECT(n_freed == 2);
    EXPECT(freed[0] == page && freed[1] == page + 4096);

    EXPECT(mc_host_unregister(ctx, buf + 100 + 8192) == MC_OK);
    EXPECT(n_freed == 3);
    EXPECT(freed[2] == page + 8192);

    /* Flags: a bit no flag names, READ_ONLY (unsupported on this device), IOMEMORY
     * (RM's NV_ERR_INVALID_FLAGS), and RM's refusal of a range it will not map. */
    EXPECT(mc_host_register(ctx, buf + 100, 8192, 0x10) == MC_EINVAL);
    EXPECT(mc_host_register(ctx, buf + 100, 8192, MC_HOST_REGISTER_READ_ONLY) == MC_EUNSUPPORTED);
    EXPECT(mc_host_register(ctx, buf + 100, 8192, MC_HOST_REGISTER_IOMEMORY) == MC_EINVAL);
    EXPECT(n_io_calls == 1);
    EXPECT(mc_host_register(ctx, buf + 100, 8192,
                            MC_HOST_REGISTER_PORTABLE | MC_HOST_REGISTER_DEVICEMAP) == MC_OK);
    EXPECT(mc_host_register(ctx, buf + 100, 8192, 0) == MC_EHOST_MEMORY_ALREADY_REGISTERED);

    /* mc_gpu_va: the flags must be 0; a registration of this context, and of another
     * context through the process index, answer GPU VA == CPU VA (exact base only). */
    {
        mc_ctx_t *other = calloc(1, sizeof(*other));
        uint64_t va = 0;

        other->uvm_fd = 3;
        EXPECT(mc_gpu_va(ctx, buf + 100, 1, &va) == MC_EINVAL && va == 0);
        EXPECT(mc_gpu_va(ctx, buf + 100, 0, &va) == MC_OK && va == page + 100);
        EXPECT(mc_gpu_va(other, buf + 100, 0, &va) == MC_OK && va == page + 100);
        EXPECT(mc_gpu_va(other, buf + 101, 0, &va) == MC_EINVAL && va == 0);
        free(other);
    }

    EXPECT(mc_host_unregister(ctx, buf + 100) == MC_OK);
    EXPECT(mc_host_unregister(ctx, buf + 100) == MC_EHOST_MEMORY_NOT_REGISTERED);

    rm_refuses = NV_ERR_INVALID_ADDRESS;
    EXPECT(mc_host_register(ctx, buf, 4096, 0) == MC_EINVAL);
    rm_refuses = NV_ERR_NO_MEMORY;
    EXPECT(mc_host_register(ctx, buf, 4096, 0) == MC_EIOCTL);
    rm_refuses = NV_OK;

    free(buf);
    free(ctx->allocs);
    free(ctx);
    if (failures == 0) {
        printf("mc_host_register_test: ok\n");
    }

    return failures != 0;
}
