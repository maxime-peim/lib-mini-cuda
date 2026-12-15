/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * hal/methods.h — the GPU method-stream emitters.
 *
 * Everything here is pure encoding: given a pushbuffer cursor and some
 * addresses, produce method words.  Nothing opens a file descriptor, touches
 * a channel, or fences.  The submission mechanics that consume these streams
 * (produce -> fence -> publish, USERD, doorbell) live in channel/submit.c.
 *
 * These are the ONLY functions in libmc that emit GPU method words.  Keeping
 * that true is what makes the architecture work tractable: when a class id or
 * a method encoding has to vary per architecture, there is exactly one place
 * to thread it through.  hal/method_abi.h carries the compile-time proof that
 * the encodings really are shared across the classes we target.
 */
#ifndef MC_HAL_METHODS_H
#define MC_HAL_METHODS_H

#include "hal/arch.h"

#include <stdint.h>

/* Build the copy-engine method stream for one CE copy.  Returns the
 * pushbuffer-end pointer (caller computes byte length as
 * (end - pb) * sizeof(uint32_t)). */
uint32_t *mc__write_transfer_methods(const mc_arch_desc_t *arch, uint32_t *pb, uint64_t src_va,
                                     uint64_t dst_va, uint32_t nbytes, uint64_t sema_va,
                                     uint32_t sema_payload);

/* Write one GPFIFO entry describing a pushbuffer segment.  Returns the number
 * of ring entries consumed (more than one when an extended-base opcode is
 * needed for a pushbuffer above 2^40). */
uint32_t mc__write_gp_entry(const mc_arch_desc_t *arch, volatile uint32_t *gpfifo_ring,
                            uint32_t gp_put_index, uint32_t ring_entries, uintptr_t pb_cpu_va,
                            uint32_t pb_offset, uint32_t method_bytes);

/* Host semaphore methods, executed by PBDMA on any channel.  `subch` is the
 * channel's own subchannel.
 *
 * Acquire makes the channel wait until the 32-bit cell at sema_va reaches
 * `payload`, compared circularly as the channel timelines are.  Release
 * writes `payload` there once all earlier work on the channel is idle. */
uint32_t *mc__write_sem_acquire(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint32_t payload);
uint32_t *mc__write_sem_release(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint32_t payload);

/* Stream memory operations (cuStreamWriteValue, cuStreamWaitValue), as libcuda
 * encodes them on an A2 (libcuda-research stream/memops):
 *   - mc__write_membar: the MEMBAR (MEM_OP_A..D) a write-value op begins with;
 *   - mc__write_sem_value: a release of `value` at `sema_va`, 32 or 64 bits
 *     wide, without a WFI: SEM_EXECUTE 0x1 or 0x1000001;
 *   - mc__write_sem_wait: an acquire until the cell at `sema_va` satisfies
 *     `cond` against `value` (MC_SEM_* below), 32 or 64 bits wide: 0x1000
 *     (equal), 0x1003 (>= circular), 0x1004 (AND), 0x1005 (NOR), with the
 *     64-bit size bit (0x1000000) and the high payload word;
 *   - mc__write_sem_timestamp: a release of a zero payload that also writes
 *     the GPU timer (ns) to the 8 bytes at sema_va + 8, after a WFI: the timing
 *     record of an event (stream/timing.c). */
enum mc_sem_cond {
    MC_SEM_EQ = 0,
    MC_SEM_GEQ = 1,
    MC_SEM_AND = 2,
    MC_SEM_NOR = 3,
};

/* Stream memory operations: a MEMBAR, a release of a value to a cell (64-bit
 * when `wide`), an acquire of a cell against a value, and a timestamp release
 * (the GPU timer at the slot's +8).  The cell must be below 2^40 (stream/memops.c
 * sema_va). */
uint32_t *mc__write_membar(uint32_t *pb, uint32_t subch);
uint32_t *mc__write_sem_value(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint64_t value,
                              bool wide);
uint32_t *mc__write_sem_wait(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint64_t value,
                             bool wide, enum mc_sem_cond cond);
uint32_t *mc__write_sem_timestamp(uint32_t *pb, uint32_t subch, uint64_t sema_va);

/* Per-channel one-time compute setup: bind the compute class to its
 * subchannel and program the shader memory windows at lmem_window and
 * smem_window, VAs nothing in the channel's VA space may use.  Callers emit it
 * once per channel and record that they have: the binding is sticky for the
 * channel. */
uint32_t *mc__compute_write_setup(const mc_arch_desc_t *arch, uint64_t lmem_window,
                                  uint64_t smem_window, uint32_t *pb);

/* Drop the SM instruction cache, for a launch from code that may sit at a VA
 * other code was fetched from before. */
uint32_t *mc__compute_write_invalidate_code(const mc_arch_desc_t *arch, uint32_t *pb);

/* Launch one QMD and release a report semaphore when it retires.
 *
 * `invalidate_caches` prepends INVALIDATE_SHADER_CACHES_NO_WFI(CONSTANT,
 * GLOBAL_DATA).  Callers that reuse one CB0 GPU VA and patch its contents
 * between launches MUST pass true: the SM front-end's constant cache is keyed
 * by GPU VA, so without it the second launch reads the first launch's
 * arguments.  The observed symptom is iteration 0 succeeding and iteration 1
 * hanging, because the kernel re-reads a stale gp_put and its USERD store
 * becomes a no-op that never wakes PBDMA.
 *
 * Callers whose arguments are identical on every launch may pass false. */
uint32_t *mc__compute_write_launch(const mc_arch_desc_t *arch, uint32_t *pb, uint64_t qmd_gpu_va,
                                   uint64_t sema_va, uint32_t sema_payload, bool invalidate_caches);

/* measured: A2 615.71.09; varies with the libcuda release.  The largest host
 * copy libcuda sends inline (libcuda-research stream/pool_map, size-24576 inline,
 * size-24577 on a copy TSG). */
#define MC_INLINE_COPY_MAX 24576u

/* The pushbuffer bytes an inline write of `n` bytes takes, its methods and
 * report included. */
#define MC_INLINE_COPY_BYTES(n) ((((n) + 3u) & ~3u) + 64u)

/* Write `n` (1 to MC_INLINE_COPY_MAX) bytes from `src` to `dst_va` inline,
 * through the compute object's LOAD_INLINE_DATA, then release `sema_payload`
 * at `sema_va` with a report semaphore: libcuda's host-to-device copy of up
 * to 24 KiB (stream/pool_map): OFFSET_OUT, LINE_LENGTH_IN n, LINE_COUNT 1,
 * LAUNCH_DMA pitch with no system membar (0x41), and the bytes in ceil(n/4)
 * words.  The compute object must already be bound (mc__compute_write_setup). */
uint32_t *mc__compute_write_inline(const mc_arch_desc_t *arch, uint32_t *pb, uint64_t dst_va,
                                   const void *src, uint32_t n, uint64_t sema_va,
                                   uint32_t sema_payload);

#endif /* MC_HAL_METHODS_H */
