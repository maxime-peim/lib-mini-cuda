/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/vaspace.h — the process-wide VA pool and the device windows,
 * implemented by gpu/vaspace.c.  The carrier VA spaces are
 * experimental/carrier_vas.h's.
 *
 * The VA pool is the Paper-F1 anchor: a CPU VA that UVM maps is also the GPU
 * VA, so the reservation is process-global and claimed before anything else
 * can mmap into that range.  Its users are channel bring-up (the UVM channel
 * window, pushbuffers and semaphores), the mempool's free markers, prefetch
 * semaphores and the UVM channel window.  Device windows are outside it.
 */
#ifndef MC_GPU_VASPACE_H
#define MC_GPU_VASPACE_H

#include <mc/mc.h>

#include <nvtypes.h>

/* ── The VA pool ─────────────────────────────────────────────────────────── */

/* Take a reference on the process-wide pool, reserving `bytes` on the first (the
 * size mc_driver_init computes from the visible GPUs).  Pairs with mc__va_pool_fini;
 * the last release unmaps the whole window, so a later mc_init starts from a fresh
 * pool.  mc_driver_init holds one reference for the process. */
int mc__va_pool_init(NvU64 bytes);
void mc__va_pool_fini(void);

/* The end of the pool's reservation, 0 when there is none (mempool.c places the first
 * mempool after it). */
NvU64 mc__va_pool_end(void);

/* Reserve `size` bytes (rounded up to 2 MiB) of PROT_NONE pool space, returning
 * its base, or nullptr once the pool is exhausted.  `label` is for diagnostics. */
void *mc__va_pool_reserve(NvU64 size, const char *label);

/* A stream alias's VA: mc__va_pool_reserve, or once the pool is full a PROT_NONE
 * mapping just below the pool, under 2^40 (libcuda's overflow slot).  Release it with
 * mc__va_pool_unmap either way.  nullptr when neither can be had. */
void *mc__va_alias_reserve(NvU64 size, const char *label);

/* Unmap a CPU mapping.  Inside the pool the range, which must be one whole
 * mc__va_pool_reserve, goes back to PROT_NONE and to the pool: a later
 * reservation that fits takes it, as libcuda reuses a destroyed context's
 * addresses. */
void mc__va_pool_unmap(void *ptr, NvU64 size);

/* ── Device windows ──────────────────────────────────────────────────────── */

/* Reserve `size` bytes (a multiple of 2 MiB) of PROT_NONE address space for
 * device blocks and return its base, or 0.  A nonzero `hint` is tried first;
 * when it is refused, the kernel places the window, aligned to `align` (a
 * power of two).  As libcuda does, the kernel-placed reservation is the size
 * plus `align` less a page, unmapped at both ends to keep the window from the
 * first `align` boundary (memory/mem_alloc and memory/mem_block in
 * libcuda-research's parity probes).  Release it with mc__va_window_release. */
NvU64 mc__va_window_reserve(NvU64 size, NvU64 hint, NvU64 align);

/* Unmap a window that mc__va_window_reserve returned. */
void mc__va_window_release(NvU64 base, NvU64 size);

/* Back [va, va + size) of a window with shared anonymous pages (fd < 0), as
 * libcuda does for a pinned host block, or with the UVM fd at offset `va`, as
 * it does for managed memory (memory/mem_host_block and mem_managed_block in
 * libcuda-research).  Returns false if the mapping fails. */
bool mc__va_window_back(NvU64 va, NvU64 size, int fd);

/* Return a backed range to PROT_NONE, so it reserves address space again. */
void mc__va_window_unback(NvU64 va, NvU64 size);

#endif /* MC_GPU_VASPACE_H */
