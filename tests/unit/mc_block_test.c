/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_block_test — block placement: the bit runs it is built on (first fit
 * over a window's 2 MiB slots, the set and clear that record a block), device
 * and host pieces, and the window policy.  No GPU; the driver and the window
 * are fakes that count the calls made.
 *
 * Where a check names libcuda's driver calls or their order, the comment above
 * it cites the card they were measured in (reverse/parity/cards/memory in
 * libcuda-research).  The other counts are libmc's own, and the state they
 * come to is what matters.
 */

#include "base/bits.h"
#include "context/context.h"
#include "gpu/device_table.h"
#include "gpu/gpu.h"
#include "memory/block.h"

#include <nvtypes.h>

#include <nvstatus.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define EXPECT(cond, msg)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                                   \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* The driver and the window are replaced by counters, so the placement can be
 * checked against the calls it makes.  The window is always at this base. */
#define FAKE_WINDOW 0x10000000000ULL

static int rm_allocs;
static int rm_frees;
static int uvm_maps;
static int uvm_frees;
static NvU64 last_alloc_size;

NvU64 __wrap_mc__va_window_reserve(NvU64 size, NvU64 hint, NvU64 align);
void __wrap_mc__va_window_release(NvU64 base, NvU64 size);
NV_STATUS __wrap_mc__rm_alloc_device_block(int ctl_fd, NvHandle root, NvHandle device, NvU64 size,
                                           bool cached, NvHandle *out_handle);
NV_STATUS __wrap_mc__rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent,
                                    NvHandle h_target, const char *label);
NV_STATUS __wrap_mc__uvm_map_buffer_range_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                             const NvU8 inst_uuid[NV_UUID_LEN], NvHandle h_memory,
                                             NvU64 base, NvU64 size, NvU64 offset,
                                             const char *label);
NV_STATUS __wrap_mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label);
bool __wrap_mc__va_window_back(NvU64 va, NvU64 size, int fd);
void __wrap_mc__va_window_unback(NvU64 va, NvU64 size);
NV_STATUS __wrap_mc__rm_alloc_os_descriptor_at(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                               NvU64 size, NvHandle *out_handle);

NV_STATUS __wrap_mc__rm_alloc_sysmem_block_at(int ctl_fd, NvHandle root, NvHandle device, NvU64 va,
                                              NvU64 size, bool write_combined, NvHandle *out_handle,
                                              NvP64 *out_rm_map);
NV_STATUS __wrap_mc__rm_unmap_memory(int ctl_fd, NvHandle client, NvHandle device, NvHandle hmem,
                                     NvP64 rm_address);

NV_STATUS __wrap_mc__uvm_validate_va_range(int uvm_fd, NvU64 base, NvU64 length);
NV_STATUS __wrap_mc__uvm_disable_read_duplication(int uvm_fd, NvU64 base, NvU64 length);
NV_STATUS __wrap_mc__uvm_unset_accessed_by(int uvm_fd, NvU64 base, NvU64 length,
                                           const NvU8 uuid[NV_UUID_LEN]);
NV_STATUS __wrap_mc__uvm_unset_preferred_location(int uvm_fd, NvU64 base, NvU64 length);
mc_status_t __wrap_mc__gpu_count(int *count);
mc_status_t __wrap_mc__gpu_lookup(int ordinal, mc_gpu_t *out);

/* The first byte of each processor an accessed-by clear named, in order. */
static NvU8 cleared[8];
static int clears;

static int managed_ranges;
static NvU64 reset_base;
static NvU64 reset_len;
static int resets;
static int windows_released;
static int backs;
static int unbacks;
static int os_descriptors;
static int wc_blocks;
static NvP64 last_unmapped;
/* The release calls in order: 'u' unmap, 'n' unback, 'f' free. */
static char releases[16];
static int release_len;

static void released(char what) {
    if (release_len < (int)sizeof(releases) - 1) {
        releases[release_len++] = what;
        releases[release_len] = '\0';
    }
}

static NvU64 window_sizes[4];
static NvU64 window_aligns[4];
static int windows_reserved;
static bool fail_next_reserve;

/* Every test starts from no calls made. */
static void reset_fakes(void) {
    rm_allocs = 0;
    rm_frees = 0;
    uvm_maps = 0;
    uvm_frees = 0;
    last_alloc_size = 0;
    backs = 0;
    unbacks = 0;
    os_descriptors = 0;
    wc_blocks = 0;
    managed_ranges = 0;
    resets = 0;
    windows_released = 0;
    last_unmapped = 0;
    release_len = 0;
    windows_reserved = 0;
    fail_next_reserve = false;
}

NvU64 __wrap_mc__va_window_reserve(NvU64 size, NvU64 hint, NvU64 align) {
    (void)hint;
    if (windows_reserved < 4) {
        window_sizes[windows_reserved] = size;
        window_aligns[windows_reserved] = align;
    }

    windows_reserved++;
    if (fail_next_reserve) {
        fail_next_reserve = false;
        return 0;
    }

    return FAKE_WINDOW;
}

void __wrap_mc__va_window_release(NvU64 base, NvU64 size) {
    (void)base;
    (void)size;
    windows_released++;
}

NV_STATUS __wrap_mc__uvm_validate_va_range(int uvm_fd, NvU64 base, NvU64 length) {
    (void)uvm_fd;
    (void)base;
    (void)length;
    managed_ranges++;
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_disable_read_duplication(int uvm_fd, NvU64 base, NvU64 length) {
    (void)uvm_fd;
    (void)base;
    (void)length;
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_unset_accessed_by(int uvm_fd, NvU64 base, NvU64 length,
                                           const NvU8 uuid[NV_UUID_LEN]) {
    (void)uvm_fd;
    (void)base;
    (void)length;
    if (clears < (int)sizeof(cleared)) {
        cleared[clears] = uuid[0];
    }

    clears++;
    return NV_OK;
}

/* Two visible GPUs, instance UUIDs 0xa0... and 0xa1... */
mc_status_t __wrap_mc__gpu_count(int *count) {
    *count = 2;
    return MC_OK;
}

mc_status_t __wrap_mc__gpu_lookup(int ordinal, mc_gpu_t *out) {
    *out = (mc_gpu_t){};
    out->inst_uuid[0] = (NvU8)(0xa0 + ordinal);
    return MC_OK;
}

/* The last call of a managed reset, so one count per reset. */
NV_STATUS __wrap_mc__uvm_unset_preferred_location(int uvm_fd, NvU64 base, NvU64 length) {
    (void)uvm_fd;
    resets++;
    reset_base = base;
    reset_len = length;
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_alloc_device_block(int ctl_fd, NvHandle root, NvHandle device, NvU64 size,
                                           bool cached, NvHandle *out_handle) {
    EXPECT(!cached, "a cuMemAlloc block is not COHERENCY_CACHED");
    (void)ctl_fd;
    (void)root;
    (void)device;
    rm_allocs++;
    last_alloc_size = size;
    *out_handle = (NvHandle)(0x100 + rm_allocs);
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_free_handle(int ctl_fd, NvHandle h_root, NvHandle h_parent,
                                    NvHandle h_target, const char *label) {
    (void)ctl_fd;
    (void)h_root;
    (void)h_parent;
    (void)h_target;
    (void)label;
    rm_frees++;
    released('f');
    return NV_OK;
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
    (void)base;
    (void)size;
    (void)offset;
    (void)label;
    uvm_maps++;
    return NV_OK;
}

NV_STATUS __wrap_mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label) {
    (void)uvm_fd;
    (void)base;
    (void)label;
    uvm_frees++;
    return NV_OK;
}

bool __wrap_mc__va_window_back(NvU64 va, NvU64 size, int fd) {
    (void)fd;
    (void)va;
    (void)size;
    backs++;
    return true;
}

void __wrap_mc__va_window_unback(NvU64 va, NvU64 size) {
    (void)va;
    (void)size;
    unbacks++;
    released('n');
}

NV_STATUS __wrap_mc__rm_alloc_sysmem_block_at(int ctl_fd, NvHandle root, NvHandle device, NvU64 va,
                                              NvU64 size, bool write_combined, NvHandle *out_handle,
                                              NvP64 *out_rm_map) {
    (void)ctl_fd;
    (void)root;
    (void)device;
    (void)va;
    EXPECT(write_combined, "only write-combined host blocks are made here");
    wc_blocks++;
    last_alloc_size = size;
    *out_handle = (NvHandle)(0x300 + wc_blocks);
    *out_rm_map = (NvP64)(0x5000ULL + (NvU64)wc_blocks);
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_unmap_memory(int ctl_fd, NvHandle client, NvHandle device, NvHandle hmem,
                                     NvP64 rm_address) {
    (void)ctl_fd;
    (void)client;
    (void)device;
    (void)hmem;
    last_unmapped = rm_address;
    released('u');
    return NV_OK;
}

NV_STATUS __wrap_mc__rm_alloc_os_descriptor_at(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                               NvU64 size, NvHandle *out_handle) {
    (void)dev_fd;
    (void)root;
    (void)device;
    (void)va;
    os_descriptors++;
    last_alloc_size = size;
    *out_handle = (NvHandle)(0x200 + os_descriptors);
    return NV_OK;
}

/* Host pieces, as libcuda's cuMemAllocHost placed them on an A2
 * (probes/memory/mem_host_block): host and device blocks share the window
 * slots but never a block, and a large host object is whole pages that take
 * whole slots. */
static void test_host_blocks(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    int blk[4];
    NvU64 va[4];

    reset_fakes();
    EXPECT(ctx != nullptr, "calloc ctx");
    if (ctx == nullptr) {
        return;
    }

    va[0] = mc__block_alloc(ctx, 65536, MC_BLOCK_HOST, &blk[0]);
    va[1] = mc__block_alloc(ctx, 65536, MC_BLOCK_HOST, &blk[1]);
    EXPECT(va[0] == FAKE_WINDOW && va[1] == FAKE_WINDOW + 65536,
           "64 KiB host pieces share a block");
    EXPECT(backs == 1 && os_descriptors == 1 && rm_allocs == 0 && uvm_maps == 1,
           "a host block backs the slot, describes it to RM and maps it");
    EXPECT(last_alloc_size == 2ULL << 20, "the host block is 2 MiB");
    mc__block_free(ctx, blk[0], va[0], 65536);
    EXPECT(unbacks == 0, "the block stays while a piece holds it");
    mc__block_free(ctx, blk[1], va[1], 65536);
    EXPECT(unbacks == 1 && uvm_frees == 1 && rm_frees == 1, "the last piece releases the block");

    /* Interleaved: device 2 MiB, host 2 MiB, device 2 MiB, then 4 KiB of host
     * memory goes to a new host block, not into a device one. */
    va[0] = mc__block_alloc(ctx, 2ULL << 20, MC_BLOCK_DEVICE, &blk[0]);
    va[1] = mc__block_alloc(ctx, 2ULL << 20, MC_BLOCK_HOST, &blk[1]);
    va[2] = mc__block_alloc(ctx, 2ULL << 20, MC_BLOCK_DEVICE, &blk[2]);
    va[3] = mc__block_alloc(ctx, 4096, MC_BLOCK_HOST, &blk[3]);
    EXPECT(va[1] == FAKE_WINDOW + (2ULL << 20) && va[2] == FAKE_WINDOW + (4ULL << 20) &&
               va[3] == FAKE_WINDOW + (6ULL << 20),
           "device and host blocks share the window slots in order");
    for (int i = 0; i < 4; i++) {
        mc__block_free(ctx, blk[i], va[i], i == 3 ? 4096 : 2ULL << 20);
    }

    /* 2 MiB + 4 KiB is a 0x201000-byte object over two slots; its tail is not
     * shared, so 4 KiB goes past both. */
    va[0] = mc__block_alloc(ctx, (2ULL << 20) + 4096, MC_BLOCK_HOST, &blk[0]);
    EXPECT(last_alloc_size == 0x201000, "a large host object is page-rounded");
    va[1] = mc__block_alloc(ctx, 4096, MC_BLOCK_HOST, &blk[1]);
    EXPECT(va[1] == va[0] + (4ULL << 20), "the large host object takes whole slots");

    mc__block_fini(ctx);
    free(ctx);
}

/* Write-combined pieces, as libcuda's cuMemHostAlloc(WRITECOMBINED) placed
 * them on an A2 (probes/memory/mem_host_block): a block of their own, never
 * a cached one, released by unmapping it from RM, re-reserving the slots,
 * then freeing it. */
static void test_wc_blocks(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    int blk[3];
    NvU64 va[3];

    reset_fakes();
    EXPECT(ctx != nullptr, "calloc ctx");
    if (ctx == nullptr) {
        return;
    }

    va[0] = mc__block_alloc(ctx, 4096, MC_BLOCK_HOST, &blk[0]);
    va[1] = mc__block_alloc(ctx, 65536, MC_BLOCK_HOST_WC, &blk[1]);
    va[2] = mc__block_alloc(ctx, 65536, MC_BLOCK_HOST_WC, &blk[2]);
    EXPECT(va[1] == FAKE_WINDOW + (2ULL << 20) && va[2] == va[1] + 65536,
           "write-combined pieces share a block of their own");
    EXPECT(wc_blocks == 1 && os_descriptors == 1 && backs == 1,
           "a write-combined block is RM's memory, not the window's pages");

    release_len = 0;
    mc__block_free(ctx, blk[1], va[1], 65536);
    EXPECT(release_len == 0, "the block stays while a piece holds it");
    mc__block_free(ctx, blk[2], va[2], 65536);
    /* libcuda's write-combined free: UVM_FREE, RM_UNMAP_MEMORY, RM_FREE
     * (cards/memory/cuMemFreeHost.md, probe memory/mem_host).  The slots go back
     * to PROT_NONE between the unmap and the free. */
    EXPECT(strcmp(releases, "unf") == 0, "unmap, slots back to PROT_NONE, then free");
    EXPECT(last_unmapped == (NvP64)0x5001ULL, "the unmap takes the block's RM key");

    /* A large write-combined object is page-rounded too. */
    va[1] = mc__block_alloc(ctx, (2ULL << 20) + 4096, MC_BLOCK_HOST_WC, &blk[1]);
    EXPECT(last_alloc_size == 0x201000, "a large write-combined object is page-rounded");

    mc__block_fini(ctx);
    free(ctx);
}

/* Managed pieces, as libcuda's cuMemAllocManaged placed them on an A2
 * (probes/memory/mem_managed_block): blocks in windows of their own, released
 * with their last block; no RM object and no external UVM range; every
 * piece's free drops the advice on the pages it touches. */
static void test_managed_blocks(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    int blk[3];
    NvU64 va[3];

    reset_fakes();
    EXPECT(ctx != nullptr, "calloc ctx");
    if (ctx == nullptr) {
        return;
    }

    mc__block_init(ctx);
    va[0] = mc__block_alloc(ctx, 1, MC_BLOCK_MANAGED, &blk[0]);
    EXPECT(windows_reserved == 2 && window_aligns[1] == (32ULL << 20),
           "managed memory opens a window of its own, kernel-placed");
    va[1] = mc__block_alloc(ctx, 4096, MC_BLOCK_MANAGED, &blk[1]);
    EXPECT(va[1] == va[0] + 512, "managed pieces are 512-byte units of one block");
    EXPECT(managed_ranges == 1 && backs == 1 && rm_allocs == 0 && os_descriptors == 0 &&
               uvm_maps == 0,
           "a managed block is a UVM range, not an RM object");
    va[2] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[2]);
    EXPECT(ctx->blocks[blk[2]].window != ctx->blocks[blk[0]].window,
           "device memory does not go into a managed window");

    memset(ctx->blocks[blk[0]].hints, 0xff, 3 * sizeof(mc_page_hint_t));
    clears = 0;
    mc__block_free(ctx, blk[1], va[1], 4096);
    EXPECT(resets == 1 && reset_base == va[0] && reset_len == 0x2000,
           "a free drops the advice on the pages the piece touches");
    EXPECT(clears == 3 && cleared[0] == 0xa0 && cleared[1] == 0xa1 &&
               cleared[2] == NV_PROCESSOR_UUID_CPU_DEFAULT.uuid[0],
           "accessed-by is cleared for each visible GPU in ordinal order, then the CPU");
    EXPECT(ctx->blocks[blk[0]].hints[0].advice == 0 &&
               ctx->blocks[blk[0]].hints[1].prefetch_type == 0 &&
               ctx->blocks[blk[0]].hints[2].advice == 0xff,
           "and forgets it, on those pages only");
    EXPECT(unbacks == 0 && windows_released == 0, "the block stays while a piece holds it");
    mc__block_free(ctx, blk[0], va[0], 1);
    EXPECT(resets == 2 && unbacks == 1 && uvm_frees == 0,
           "the last piece re-reserves the block, with no UVM_FREE");
    EXPECT(windows_released == 1, "the empty managed window is released");

    mc__block_fini(ctx);
    free(ctx);
}

/* Sub-allocation: a 2 MiB block takes pieces first fit, is released with its
 * last piece, and a larger request gets a block of its own. */
static void test_pieces(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    int blk[6];
    NvU64 va[6];
    int big_blk;
    NvU64 big;

    reset_fakes();
    EXPECT(ctx != nullptr, "calloc ctx");
    if (ctx == nullptr) {
        return;
    }

    /* Bump: the second 4 KiB piece is 4 KiB after the first, in one block. */
    va[0] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[0]);
    EXPECT(va[0] == FAKE_WINDOW, "first piece at the window base");
    EXPECT(rm_allocs == 1 && last_alloc_size == 2ULL << 20, "one 2 MiB block for the first piece");
    va[1] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[1]);
    EXPECT(va[1] == FAKE_WINDOW + 4096, "second piece bumps 4 KiB");
    EXPECT(blk[1] == blk[0] && rm_allocs == 1, "second piece shares the block");

    /* Pieces 2 and 3, then free piece 1: the hole is the first fit again. */
    va[2] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[2]);
    va[3] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[3]);
    EXPECT(va[3] == FAKE_WINDOW + 12288, "fourth piece after the third");
    mc__block_free(ctx, blk[1], va[1], 4096);
    EXPECT(rm_frees == 0 && uvm_frees == 0, "a piece freed with others live releases nothing");
    va[4] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[4]);
    EXPECT(va[4] == FAKE_WINDOW + 4096, "freed hole is reused");

    /* The first 16 KiB are live.  A 1 MiB piece takes the next free 1 MiB of
     * the same block. */
    va[5] = mc__block_alloc(ctx, 1 << 20, MC_BLOCK_DEVICE, &blk[5]);
    EXPECT(va[5] == FAKE_WINDOW + 16384, "1 MiB piece after the 16 KiB in use");
    EXPECT(blk[5] == blk[0] && rm_allocs == 1, "1 MiB piece shares the block");

    /* The block has 1 MiB - 16 KiB left, so a second 1 MiB piece opens a block at
     * the next slot. */
    {
        int other;
        NvU64 o = mc__block_alloc(ctx, 1 << 20, MC_BLOCK_DEVICE, &other);
        EXPECT(o == FAKE_WINDOW + (2ULL << 20), "a second 1 MiB piece opens the next slot");
        EXPECT(rm_allocs == 2, "second block opened");
        mc__block_free(ctx, other, o, 1 << 20);
        EXPECT(rm_frees == 1 && uvm_frees == 1, "a block with one piece is released with it");
    }

    /* Release the first block's pieces: it goes with the last one. */
    mc__block_free(ctx, blk[0], va[0], 4096);
    mc__block_free(ctx, blk[0], va[2], 4096);
    mc__block_free(ctx, blk[0], va[3], 4096);
    mc__block_free(ctx, blk[0], va[4], 4096);
    EXPECT(rm_frees == 1, "the block stays while the 1 MiB piece is live");
    mc__block_free(ctx, blk[0], va[5], 1 << 20);
    EXPECT(rm_frees == 2 && uvm_frees == 2, "the block is freed with its last piece");

    /* A request larger than a block: its own block, rounded to 2 MiB.  Its 33
     * slots do not fit the 64 MiB first window, so it opens a window of its
     * own, of its size (the fake places every window at FAKE_WINDOW). */
    big = mc__block_alloc(ctx, (64ULL << 20) + 4096, MC_BLOCK_DEVICE, &big_blk);
    EXPECT(big == FAKE_WINDOW, "a large request at its window's base");
    EXPECT(ctx->blocks[big_blk].size == (66ULL << 20), "rounded up to a 2 MiB multiple");
    EXPECT(windows_reserved == 2 && window_sizes[1] == (66ULL << 20),
           "the large request's window is its size");
    EXPECT(rm_allocs == 3, "the large request is one RM allocation");

    mc__block_fini(ctx);
    EXPECT(rm_frees == 3 && uvm_frees == 3, "fini releases the one block still live");
    free(ctx);
}

/* Placement against libcuda's on an A2 (probe memory/mem_block in
 * libcuda-research): each expected offset is the address libcuda returned,
 * less its block's base. */
static void test_libcuda_placement(void) {
    static const NvU64 odd_bytes[] = {1, 1, 4097, 1, 65536, 1, 65537, 1};
    static const NvU64 odd_offset[] = {0x0,    0x200,   0x400,   0x1600,
                                       0x1800, 0x11800, 0x11a00, 0x21c00};
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    int blk[8];
    NvU64 va[8];

    reset_fakes();
    EXPECT(ctx != nullptr, "calloc ctx");
    if (ctx == nullptr) {
        return;
    }

    /* Odd sizes in order from a fresh block: 512-byte units, 512-byte aligned. */
    for (int i = 0; i < 8; i++) {
        va[i] = mc__block_alloc(ctx, odd_bytes[i], MC_BLOCK_DEVICE, &blk[i]);
        EXPECT(va[i] == FAKE_WINDOW + odd_offset[i], "odd size placed where libcuda placed it");
    }

    for (int i = 0; i < 8; i++) {
        mc__block_free(ctx, blk[i], va[i], odd_bytes[i]);
    }

    /* A 64 KiB hole is split: two 4 KiB requests take its first 8 KiB. */
    va[0] = mc__block_alloc(ctx, 65536, MC_BLOCK_DEVICE, &blk[0]);
    va[1] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[1]);
    mc__block_free(ctx, blk[0], va[0], 65536);
    va[2] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[2]);
    va[3] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[3]);
    EXPECT(va[2] == va[0] && va[3] == va[0] + 4096, "the hole is split first fit");
    for (int i = 1; i < 4; i++) {
        mc__block_free(ctx, blk[i], va[i], 4096);
    }

    /* 1 MiB + 4 KiB is a piece: the rest of its block serves 4 KiB. */
    va[0] = mc__block_alloc(ctx, (1ULL << 20) + 4096, MC_BLOCK_DEVICE, &blk[0]);
    va[1] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[1]);
    EXPECT(va[1] == va[0] + 0x101000 && blk[1] == blk[0],
           "a piece's block serves the next request");
    mc__block_free(ctx, blk[1], va[1], 4096);
    mc__block_free(ctx, blk[0], va[0], (1ULL << 20) + 4096);

    /* 2 MiB + 4 KiB is a 4 MiB block of its own: 4 KiB goes to a new block. */
    va[0] = mc__block_alloc(ctx, (2ULL << 20) + 4096, MC_BLOCK_DEVICE, &blk[0]);
    va[1] = mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk[1]);
    EXPECT(ctx->blocks[blk[0]].size == 4ULL << 20, "2 MiB + 4 KiB is a 4 MiB block");
    EXPECT(va[1] == va[0] + (4ULL << 20), "the large block's tail is not shared");

    mc__block_fini(ctx);
    free(ctx);
}

/* Window sizes by UVM's pageable-access answer, as libcuda's on an A2: 512 MiB
 * windows with it (native, HMM), a 64 MiB first window and 32 MiB later ones
 * without (gVisor). */
static void test_window_policy(void) {
    static const struct {
        bool pageable;
        NvU64 first;
        NvU64 later;
        NvU64 blocks; /* 2 MiB blocks the first window holds */
    } policy[] = {
        {true, 512ULL << 20, 512ULL << 20, 256},
        {false, 64ULL << 20, 32ULL << 20, 32},
    };

    for (size_t k = 0; k < sizeof(policy) / sizeof(policy[0]); k++) {
        mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
        int blk;

        EXPECT(ctx != nullptr, "calloc ctx");
        if (ctx == nullptr) {
            return;
        }

        reset_fakes();
        ctx->uvm_pageable = policy[k].pageable;
        mc__block_init(ctx);
        for (NvU64 i = 0; i < policy[k].blocks; i++) {
            mc__block_alloc(ctx, 2ULL << 20, MC_BLOCK_DEVICE, &blk);
        }

        EXPECT(windows_reserved == 1, "the first window holds its blocks");
        mc__block_alloc(ctx, 2ULL << 20, MC_BLOCK_DEVICE, &blk);

        EXPECT(windows_reserved == 2, "the block after a full first window opens a second");
        EXPECT(window_sizes[0] == policy[k].first, "first window size");
        EXPECT(window_sizes[1] == policy[k].later, "later window size");
        EXPECT(window_aligns[1] == policy[k].later, "a later window is aligned to its size");
        mc__block_fini(ctx);
        free(ctx);
    }
}

/* On a board whose layout was measured, the first window starts with
 * libcuda's context region left empty; a pool range taken from the window
 * goes after its last occupied slot, and comes back when given. */
static void test_context_region(void) {
    static const struct {
        const char *board;
        NvU64 region;
    } boards[] = {{"NVIDIA A2", 0x7c00000ULL}, {"NVIDIA L4", 0}};

    for (size_t k = 0; k < sizeof(boards) / sizeof(boards[0]); k++) {
        mc_dev_info_t info = {};
        mc_gpu_t gpu = {.info = &info};
        mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
        NvU64 after;
        int blk;

        EXPECT(ctx != nullptr, "calloc ctx");
        if (ctx == nullptr) {
            return;
        }

        reset_fakes();
        snprintf(info.name, sizeof(info.name), "%s", boards[k].board);
        ctx->gpu = &gpu;
        ctx->uvm_pageable = true;
        mc__block_init(ctx);
        EXPECT(mc__block_alloc(ctx, 2ULL << 20, MC_BLOCK_DEVICE, &blk) ==
                   FAKE_WINDOW + boards[k].region,
               "the first block follows the context region");
        after = FAKE_WINDOW + boards[k].region + (2ULL << 20);
        EXPECT(mc__block_window_take(ctx, 192ULL << 20) == after,
               "a range goes after the last occupied slot");
        mc__block_window_give(ctx, after, 192ULL << 20);
        EXPECT(mc__block_window_take(ctx, 192ULL << 20) == after, "a given range comes back");
        EXPECT(mc__block_window_take(ctx, 512ULL << 20) == 0, "no room, no range");
        mc__block_fini(ctx);
        free(ctx);
    }
}

/* A first window that could not be reserved at init is retried at the first
 * allocation, still at its first-window size. */
static void test_first_window_retry(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    int blk;

    reset_fakes();
    EXPECT(ctx != nullptr, "calloc ctx");
    if (ctx == nullptr) {
        return;
    }

    fail_next_reserve = true;
    mc__block_init(ctx);
    EXPECT(mc__block_alloc(ctx, 4096, MC_BLOCK_DEVICE, &blk) == FAKE_WINDOW,
           "the retry places the piece");
    EXPECT(windows_reserved == 2 && window_sizes[1] == (64ULL << 20),
           "the retried first window is 64 MiB without pageable access");
    mc__block_fini(ctx);
    free(ctx);
}

/* Blocks past 4 GiB are placed as any other.  On a pageable GPU a 1 TiB managed
 * block reserves 1 TiB in one 512 MiB-aligned window (the reservation of
 * libcuda's export, cards/memory/cuMemAllocManaged); a 32 GiB device block asks
 * RM for 32 GiB in one call; past MC_BLOCK_MAX_BYTES nothing is reserved. */
static void test_large_blocks(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    int blk = -1;
    NvU64 va;

    reset_fakes();
    EXPECT(ctx != nullptr, "calloc ctx");
    if (ctx == nullptr) {
        return;
    }

    ctx->uvm_pageable = true;
    va = mc__block_alloc(ctx, 1ULL << 40, MC_BLOCK_MANAGED, &blk);
    EXPECT(va == FAKE_WINDOW && windows_reserved == 1 && window_sizes[0] == (1ULL << 40) &&
               window_aligns[0] == (512ULL << 20),
           "a 1 TiB managed block reserves 1 TiB, 512 MiB aligned");
    EXPECT(backs == 1 && managed_ranges == 1 && rm_allocs == 0,
           "a 1 TiB managed block is one UVM range, backed on touch");
    EXPECT(ctx->blocks[blk].size == (1ULL << 40), "the block holds all 1 TiB");
    mc__block_free(ctx, blk, va, 1ULL << 40);
    EXPECT(unbacks == 1 && windows_released == 1, "a 1 TiB managed free releases its window");

    reset_fakes();
    va = mc__block_alloc(ctx, 32ULL << 30, MC_BLOCK_DEVICE, &blk);
    EXPECT(va == FAKE_WINDOW && rm_allocs == 1 && last_alloc_size == (32ULL << 30),
           "a 32 GiB device block is one RM allocation of 32 GiB");
    EXPECT(window_sizes[0] == (32ULL << 30), "its window is 32 GiB");
    mc__block_free(ctx, blk, va, 32ULL << 30);
    /* The context's first device window stays for its life (block.h). */
    EXPECT(rm_frees == 1 && windows_released == 0 && ctx->windows[0].first,
           "a 32 GiB device free releases RM, the first window kept");

    reset_fakes();
    EXPECT(mc__block_alloc(ctx, MC_BLOCK_MAX_BYTES + 1, MC_BLOCK_MANAGED, &blk) == 0 &&
               windows_reserved == 0 && backs == 0,
           "past MC_BLOCK_MAX_BYTES nothing is reserved");
    mc__block_fini(ctx);
    free(ctx);
}

/* The bit runs placement is built on. */
static void test_bit_runs(void) {
    uint64_t bits[4] = {0, 0, 0, 0};

    /* Empty: the first run starts at 0. */
    EXPECT(mc__bits_find_run(bits, 256, 1) == 0, "empty bitmap: one slot at 0");
    EXPECT(mc__bits_find_run(bits, 256, 256) == 0, "empty bitmap: whole window at 0");
    EXPECT(mc__bits_find_run(bits, 256, 257) == -1, "run longer than the window does not fit");
    EXPECT(mc__bits_find_run(bits, 256, 0) == -1, "a zero-length run is refused");

    /* A block at slot 0 of 3 slots, then one at 5: the first hole that fits 2
     * slots is at 3, and 4 slots must go past the second block. */
    mc__bits_set_run(bits, 0, 3);
    mc__bits_set_run(bits, 5, 1);
    EXPECT(mc__bits_find_run(bits, 256, 1) == 3, "one slot goes in the first hole");
    EXPECT(mc__bits_find_run(bits, 256, 2) == 3, "two slots fit the hole at 3");
    EXPECT(mc__bits_find_run(bits, 256, 3) == 6, "three slots skip the hole that is too short");
    EXPECT(mc__bits_find_run(bits, 256, 250) == 6, "the rest of the window after slot 5");

    /* Clearing the block at 0 opens a hole of 5 slots at the front (0 to 4). */
    mc__bits_clear_run(bits, 0, 3);
    EXPECT(mc__bits_find_run(bits, 256, 5) == 0, "a cleared run is reusable from its start");
    EXPECT(mc__bits_find_run(bits, 256, 6) == 6, "a run longer than the hole goes past it");

    /* Runs that cross a 64-bit word boundary. */
    {
        uint64_t wide[2] = {0, 0};
        mc__bits_set_run(wide, 60, 8);
        EXPECT(mc__bits_find_run(wide, 128, 1) == 0, "bits before the crossing are clear");
        EXPECT(mc__bits_find_run(wide, 128, 60) == 0, "the head is a 60-slot hole");
        EXPECT(mc__bits_find_run(wide, 128, 61) == -1, "no run longer than the free tail");
        mc__bits_set_run(wide, 0, 60);
        EXPECT(mc__bits_find_run(wide, 128, 60) == 68, "the free tail after a crossing block");
        EXPECT(wide[0] == ~0ULL, "the two runs fill word 0");
        EXPECT(wide[1] == 0xFULL, "the crossing run leaves word 1 with its low four bits");
        mc__bits_clear_run(wide, 0, 60);
        EXPECT(wide[0] == 0xF000000000000000ULL, "clear run keeps the crossing run's top bits");
        mc__bits_clear_run(wide, 60, 8);
        EXPECT(wide[0] == 0 && wide[1] == 0, "clear run empties both words");
    }
}

int main(void) {
    test_pieces();
    test_host_blocks();
    test_wc_blocks();
    test_managed_blocks();
    test_libcuda_placement();
    test_window_policy();
    test_first_window_retry();
    test_large_blocks();
    test_context_region();
    test_bit_runs();

    if (failures == 0) {
        printf("mc_block_test: ok\n");
    }

    return failures == 0 ? 0 : 1;
}
