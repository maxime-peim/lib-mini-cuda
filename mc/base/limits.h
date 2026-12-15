/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * base/limits.h — the sizes, timeouts and address-space constants the
 * library shares across its layers.  Each names the hardware or ABI constraint
 * it encodes; changing one without reading why usually costs an Xid, not a
 * compile error.  Constants that belong to one structure sit beside it.
 */
#ifndef MC_BASE_LIMITS_H
#define MC_BASE_LIMITS_H

/* GPFIFO ring entry count (power of two, PBDMA masks modulo-wise). */
#define MC_GPFIFO_ENTRIES 512

/* Buffer sizes.  The gpfifo+userd region holds the GPFIFO ring @ +0
 * and USERD @ +MC_USERD_OFFSET inside one 2 MiB alloc (UVM big-page
 * size: vidmem for the UVM channel, sysmem for the carrier-bound
 * channels).  Pushbuffer is 1 MiB of sysmem so the kernel's
 * sysmem-tracker (256-page threshold in nv-mmap.c) admits it into
 * the lookup table.  USERMODE_A is the 64 KiB VF-register aperture.
 * Semaphore is one page of sysmem — the host spins on it, so an FB
 * cell would turn every poll into a PCIe read competing with the
 * transfer it is waiting on. */
#define MC_GPFIFO_USERD_SIZE (2ULL * 1024ULL * 1024ULL)
#define MC_USERMODE_SIZE (64ULL * 1024ULL)
#define MC_SEMA_SIZE 4096
#define MC_PB_SIZE (1u * 1024u * 1024u)
/* A channel's pushbuffer is a byte ring (channel/submit.h): each submission
 * reserves the bytes it may write, MC_PB_SUBMIT_BYTES unless it asks for more,
 * up to MC_PB_SUBMIT_MAX (an inline host-to-device copy of 24 KiB and its
 * waits).  At most MC_CHANNEL_SLOTS - 1 submissions are queued per channel. */
#define MC_PB_SUBMIT_BYTES 4096u
#define MC_PB_SUBMIT_MAX (32u * 1024u)
#define MC_CHANNEL_SLOTS 256u

/* How long the experimental paths wait without progress on a channel the
 * GPU rings, and how long teardown drains a channel.  Production waits
 * have no limit and watch the channel's error notifier instead. */
#define MC_TIMEOUT_MS 2000

/* One page for a channel's error notifier: NV_CHANNELGPFIFO_NOTIFICATION
 * types of one NvNotification each. */
#define MC_ERROR_NOTIFIER_SIZE 4096u

/* measured: A2 615.71.09; varies with libcuda's channel layout.
 * USERD offset inside the shared gpfifo+userd allocation: the GPFIFO
 * ring sits at +0 and USERD at +0x2000.  That is slot 16 of the 512-byte
 * Hopper USERD slots — 4 KiB-aligned, matching libcuda's placement. */
#define MC_USERD_OFFSET 0x2000

/* measured: A2 615.71.09; varies with the visible GPU count:
 * libcuda reserves 0x200200000 bytes at 0x200000000 on the A2 host (two GPUs)
 * and 0x100200000 on the H100 VM (one): 4 GiB per visible GPU plus 2 MiB.
 * VA pool (Paper F1: CPU VA == GPU VA).  mc_driver_init reserves that range
 * at MC_VA_POOL_BASE, sized by MC_VA_POOL_BYTES, for the context's own
 * buffers (channel resources, the mempool's free markers, the prefetch
 * semaphores, the timing records, the UVM channel window) and for the stream
 * aliases of cell blocks, as libcuda does (cards/stream/cuStreamWriteValue.md
 * in libcuda-research).  Device blocks take device windows instead
 * (memory/block.c).  Each reservation is rounded up to 2 MiB (Hopper's UVM
 * big-page size) so one big-page PTE covers it with no sub-page edges. */
#define MC_VA_POOL_BASE 0x200000000ULL
#define MC_VA_POOL_ALIGN_BYTES (2ULL * 1024ULL * 1024ULL)
#define MC_VA_POOL_PER_GPU_BYTES (4ULL * 1024ULL * 1024ULL * 1024ULL)
#define MC_VA_POOL_BYTES(gpus) ((gpus) * MC_VA_POOL_PER_GPU_BYTES + MC_VA_POOL_ALIGN_BYTES)

/* NV_MEMORY_ALLOCATION_PARAMS.alignment for vidmem allocs — 64 KiB is the
 * Hopper-friendly choice matching libcuda's bundle.  Backends put it in
 * lay.vidmem_align_bytes, which core passes to mc__rm_alloc_vidmem. */
#define MC_VIDMEM_ALIGN_BYTES 0x10000ULL

/* Inner busy-wait iterations between wall-clock re-checks in the
 * semaphore-poll loops of channel/sync.c (mc__drain_channel and the channel waits).  Sized
 * so the tight inner loop spins for ~microseconds between syscalls to
 * clock_gettime — small enough to keep the timeout bound meaningful,
 * large enough that the clock syscall isn't the hot path at GB/s
 * transfer rates. */
#define MC_POLL_SPIN_ITERATIONS 65536

/* Upper bound per single CE launch (LINE_LENGTH_IN is a 32-bit byte count). */
#define MC_MAX_TRANSFER_SIZE (0xFFFFFFFFULL)

/* NV2080_CTRL_MAX_CES, without pulling the control header into every TU. */
#define MC_MAX_COPY_ENGINES 64

#endif /* MC_BASE_LIMITS_H */
