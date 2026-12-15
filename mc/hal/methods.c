/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * hal/methods.c — every GPU method word libmc emits.
 *
 * Pure encoding: no fds, no RM handles, no fences.  The submission mechanics
 * that consume these streams live in channel/submit.c.
 *
 * hal/method_abi.h is included below purely for its side effect: it holds the
 * static_assert bank proving that the NVC8B5 / NVC86F / NVC7C0 encodings used
 * here are shared by the Ampere, Ada and Blackwell classes rather than being
 * Hopper-specific.  If a class ever moves one of these fields, this file
 * stops compiling and names what moved.
 */

#define _GNU_SOURCE
#include <nvtypes.h>

#include <class/clc36f.h> /* NVC36F_DMA_INCR_* method headers */
#include <class/clc56f.h> /* NVC56F_SEM_EXECUTE_RELEASE_WFI_EN */
#include <class/clc7c0.h> /* compute method dialect (0xC7C0) */
#include <class/clc86f.h> /* NVC86F_SET_OBJECT + GP entry */
#include <class/clc8b5.h> /* NVC8B5_* copy methods; the class id is the descriptor's */
#include <nvmisc.h>

#include <assert.h>
#include <emmintrin.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
/* The compute-class methods below sit at the same offsets in every compute
 * class since Kepler.  They are taken from AMPERE_COMPUTE_A, the oldest class
 * libmc drives: the Kepler header (cla0c0.h) is gone from 615.71.09, so
 * naming it would tie the build to older releases. */
#include "base/log.h"
#include "hal/arch.h"
#include "hal/method_abi.h" /* compile-time cross-class ABI proof */
#include "hal/methods.h"

#include <class/cla06fsubch.h> /* NVA06F_SUBCHANNEL_COPY_ENGINE / _COMPUTE */
#include <class/clc6c0.h>      /* INVALIDATE_*_NO_WFI, INVALIDATE_SKED_CACHES */

/*
 * Kepler-style method header.  One 32-bit word that describes the payload
 * dwords that follow; PBDMA parses it to figure out which method addresses
 * to program and on which subchannel.
 *
 *   NVC36F_DMA_INCR_OPCODE      [31:29] = NVC36F_DMA_INCR_OPCODE_VALUE (1)
 *   NVC36F_DMA_INCR_COUNT       [28:16] = number of data dwords following
 *   NVC36F_DMA_INCR_SUBCHANNEL  [15:13] = subchannel (CE uses 4)
 *   NVC36F_DMA_INCR_ADDRESS     [11:0]  = method_address >> 2
 *
 * Subchannel NVA06F_SUBCHANNEL_COPY_ENGINE (= 4) is not arbitrary: PBDMA
 * routes methods to the engine bound to each subchannel, and our first
 * emitted method is a SET_OBJECT that binds HOPPER_DMA_COPY_A to
 * subchannel 4.  Subchannel 0 has no engine bound and would trigger
 * Xid 32 "invalid pushbuffer stream".
 */
#define INCR_HEADER_SUB(method, count, subch)                                                      \
    (DRF_DEF(C36F, _DMA_INCR, _OPCODE, _VALUE) | DRF_NUM(C36F, _DMA_INCR, _COUNT, (count)) |       \
     DRF_NUM(C36F, _DMA_INCR, _SUBCHANNEL, (subch)) |                                              \
     DRF_NUM(C36F, _DMA_INCR, _ADDRESS, (method) >> 2))
#define INCR_HEADER(method, count) INCR_HEADER_SUB((method), (count), NVA06F_SUBCHANNEL_COPY_ENGINE)

/*
 * Build the NVC8B5 method stream for a 1D CE copy.
 *
 * Direction-agnostic: src_va and dst_va are arbitrary GPU VAs — swap
 * them to get H2D vs D2H with identical machinery.  Both H2D and D2H go
 * through the same CE (COPY0/COPY1 etc. per mc__pick_non_grce_lce) because
 * a CE doesn't care about the direction of the transfer, only about
 * reading pages from src_va and writing them to dst_va.
 *
 * The stream is 18 dwords = 72 bytes and mirrors what libcuda emits on
 * H100 PCIe: the copy and its completion signal are two separate
 * LAUNCH_DMAs rather than one.  Launch 1 (0x182) moves the data and
 * carries neither a flush nor a semaphore; SET_SEMAPHORE_A/B/PAYLOAD then
 * program the release cell; launch 2 moves no data
 * (DATA_TRANSFER_TYPE=NONE) and exists only to flush and release.
 *
 * A single fused launch also works — 0x18e = NON_PIPELINED | FLUSH_ENABLE
 * | RELEASE_ONE_WORD_SEMAPHORE | SRC_PITCH | DST_PITCH — and that is the
 * value Yan et al. report from an A40 trace.  H100 libcuda does not use
 * it, so neither do we; the SM-authored path in experimental/kernels/sm_owner.cu still
 * does, for the reason given there.
 *
 * sema_va + sema_payload program a 4-byte release semaphore — the CE
 * writes sema_payload to sema_va once the transfer has committed (the
 * release launch carries FLUSH_ENABLE=TRUE).  The CPU polls this word to
 * detect completion.  libcuda releases four words (payload plus a
 * timestamp) here; the one-word form keeps that poll a single 32-bit
 * compare.
 *
 * Publishing this method stream to PBDMA is the channel-submit
 * primitives' job (mc__channel_submit / mc__channel_arm), which emit
 * the produce-fence-publish ordering internally; callers do not
 * sfence between mc__write_transfer_methods() and the publish step.
 */
uint32_t *mc__write_transfer_methods(const mc_arch_desc_t *arch, uint32_t *pb, uint64_t src_va,
                                     uint64_t dst_va, uint32_t nbytes, uint64_t sema_va,
                                     uint32_t sema_payload) {
    *pb++ = INCR_HEADER(NVC86F_SET_OBJECT, 1);
    *pb++ = arch->cls.dma_copy;

    *pb++ = INCR_HEADER(NVC8B5_OFFSET_IN_UPPER, 2);
    *pb++ = DRF_NUM(C8B5, _OFFSET_IN_UPPER, _UPPER, (NvU32)(src_va >> 32));
    *pb++ = (NvU32)src_va;

    *pb++ = INCR_HEADER(NVC8B5_OFFSET_OUT_UPPER, 2);
    *pb++ = DRF_NUM(C8B5, _OFFSET_OUT_UPPER, _UPPER, (NvU32)(dst_va >> 32));
    *pb++ = (NvU32)dst_va;

    *pb++ = INCR_HEADER(NVC8B5_LINE_LENGTH_IN, 1);
    *pb++ = nbytes;

    /* EXPERIMENT: libcuda's split form.  Launch 1 is the copy alone — no
     * flush, no semaphore (SEMAPHORE_TYPE is field 4:3 and 0 means none,
     * so it is simply omitted).  This is bit-for-bit libcuda's 0x182. */
    *pb++ = INCR_HEADER(NVC8B5_LAUNCH_DMA, 1);
    *pb++ = DRF_DEF(C8B5, _LAUNCH_DMA, _DATA_TRANSFER_TYPE, _NON_PIPELINED) |
            DRF_DEF(C8B5, _LAUNCH_DMA, _FLUSH_ENABLE, _FALSE) |
            DRF_DEF(C8B5, _LAUNCH_DMA, _SRC_MEMORY_LAYOUT, _PITCH) |
            DRF_DEF(C8B5, _LAUNCH_DMA, _DST_MEMORY_LAYOUT, _PITCH);

    /* Then the semaphore, then launch 2: release only, moves no data.
     * libcuda uses the four-word (timestamped) release here; we keep the
     * one-word form so the host's existing 4-byte poll still works, which
     * isolates the split itself as the only variable. */
    *pb++ = INCR_HEADER(NVC8B5_SET_SEMAPHORE_A, 3);
    *pb++ = DRF_NUM(C8B5, _SET_SEMAPHORE_A, _UPPER, (NvU32)(sema_va >> 32));
    *pb++ = (NvU32)sema_va;
    *pb++ = sema_payload;

    *pb++ = INCR_HEADER(NVC8B5_LAUNCH_DMA, 1);
    *pb++ = DRF_DEF(C8B5, _LAUNCH_DMA, _DATA_TRANSFER_TYPE, _NONE) |
            DRF_DEF(C8B5, _LAUNCH_DMA, _FLUSH_ENABLE, _TRUE) |
            DRF_DEF(C8B5, _LAUNCH_DMA, _SEMAPHORE_TYPE, _RELEASE_ONE_WORD_SEMAPHORE);

    return pb;
}

/*
 * Write one or two 8-byte GPFIFO entries pointing PBDMA at a method stream
 * in the pushbuffer.
 *
 * Normal GP entry format (NVC86F):
 *   ENTRY0[31:2]  NVC86F_GP_ENTRY0_GET      pb_va[31:2] (stored in-place)
 *   ENTRY0[1:0]   NVC86F_GP_ENTRY0_FETCH    0 = UNCONDITIONAL
 *   ENTRY1[7:0]   NVC86F_GP_ENTRY1_GET_HI   pb_va[39:32]
 *   ENTRY1[30:10] NVC86F_GP_ENTRY1_LENGTH   length in dwords
 *   ENTRY1[31]    NVC86F_GP_ENTRY1_SYNC     0 = PROCEED
 *
 * A single normal entry encodes 40 bits of pb_va (pb_va[39:0] — 1 TiB).
 * UVM under Paper F1 routinely places user buffers above bit 40
 * (typical VAs look like 0x7xxx_xxxx_xxxx), so the extra high bits
 * come via a separate SET_PB_SEGMENT_EXTENDED_BASE entry written
 * BEFORE the normal entry.  That control entry is identified by
 * OPCODE = 0x4 in ENTRY1[7:0], with operand pb_va[56:40] in
 * ENTRY0[24:8].  Returns 1 if no ext-base needed, else 2.
 *
 * NVC86F_GP_ENTRY0_GET takes the *semantic* value (pb_va >> 2), not
 * the pre-shifted bit pattern — DRF_NUM masks to 30 bits then shifts
 * left by 2 to place pb_va[31:2] at bit positions [31:2].  Passing
 * pb_va directly would put pb_va[29:0] at ENTRY0[29:0] and trigger
 * Xid 31 when PBDMA reads 4× the wrong address.
 *
 * An sfence is emitted at the end so the GPFIFO ring BAR1 writes are
 * flushed before the caller advances GPPut.
 */
uint32_t mc__write_gp_entry(const mc_arch_desc_t *arch, volatile uint32_t *gpfifo_ring,
                            uint32_t gp_put_index, uint32_t ring_entries, uintptr_t pb_cpu_va,
                            uint32_t pb_offset, uint32_t method_bytes) {
    uintptr_t pb_va = pb_cpu_va + pb_offset;
    /* NVC86F_GP_ENTRY1_LENGTH is a count of 32-bit dwords. */
    uint32_t length = method_bytes / (uint32_t)sizeof(uint32_t);
    uint32_t consumed = 0;
    NvU32 ext_base = (NvU32)(pb_va >> 40);
    NvU32 idx;
    NvU32 entry0;
    NvU32 entry1;

    if (ext_base != 0) {
        /* A pushbuffer at or above 2^40 needs an extended-base opcode ahead of
         * the real entry.  AMPERE_CHANNEL_GPFIFO_A has no such opcode, so on
         * that class such a pushbuffer is simply unreachable.  That is a
         * bring-up bug rather than a runtime condition -- the VA pool and every
         * channel allocation sit far below 2^40 -- so fail loudly instead of
         * emitting an entry the class cannot parse. */
        if (!arch->cap.gpfifo_has_ext_base) {
            MC_ERROR_LOG("pushbuffer VA 0x%" NvU64_fmtx " needs an extended-base GPFIFO "
                         "entry, but %s has no PB extended-base opcode",
                         (NvU64)pb_va, arch->name);
            return 0;
        }

        idx = (gp_put_index + consumed) & (ring_entries - 1);
        gpfifo_ring[idx * 2 + 0] = DRF_NUM(C86F, _GP_ENTRY0, _PB_EXTENDED_BASE_OPERAND, ext_base);
        gpfifo_ring[idx * 2 + 1] =
            DRF_DEF(C86F, _GP_ENTRY1, _OPCODE, _SET_PB_SEGMENT_EXTENDED_BASE);
        consumed++;
    }

    idx = (gp_put_index + consumed) & (ring_entries - 1);
    entry0 = DRF_NUM(C86F, _GP_ENTRY0, _GET, (NvU32)(pb_va >> 2)) |
             DRF_DEF(C86F, _GP_ENTRY0, _FETCH, _UNCONDITIONAL);
    entry1 = DRF_NUM(C86F, _GP_ENTRY1, _GET_HI, (NvU32)(pb_va >> 32)) |
             DRF_NUM(C86F, _GP_ENTRY1, _LENGTH, length) | DRF_DEF(C86F, _GP_ENTRY1, _LEVEL, _MAIN) |
             DRF_DEF(C86F, _GP_ENTRY1, _SYNC, _PROCEED);
    gpfifo_ring[idx * 2 + 0] = entry0;
    gpfifo_ring[idx * 2 + 1] = entry1;
    consumed++;

    _mm_sfence();
    return consumed;
}

/* Five consecutive host methods: SEM_ADDR_LO/HI, SEM_PAYLOAD_LO/HI and
 * SEM_EXECUTE.  ACQUIRE_SWITCH_TSG lets the scheduler run another TSG while
 * this one waits rather than spinning PBDMA on it.
 *
 * The release must wait for idle: PBDMA hands copy methods to the CE and
 * moves on, so without WFI it could write this payload before the CE writes
 * the previous one, and the timeline would run backwards.  clc86f.h defines
 * only RELEASE_WFI_DIS; the _EN value is AMPERE_CHANNEL_GPFIFO_A's, and
 * hal/method_abi.h proves the field is the same. */
static uint32_t *write_sem(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint32_t payload,
                           uint32_t execute) {
    /* SEM_ADDR_HI carries 8 bits: a higher address would be truncated.  Callers
     * refuse such a cell first (stream/memops.c sema_va), so this is a bug. */
    assert((sema_va >> 40) == 0);
    *pb++ = INCR_HEADER_SUB(NVC86F_SEM_ADDR_LO, 5, subch);
    *pb++ = DRF_NUM(C86F, _SEM_ADDR_LO, _OFFSET, (NvU32)(sema_va >> 2));
    *pb++ = DRF_NUM(C86F, _SEM_ADDR_HI, _OFFSET, (NvU32)(sema_va >> 32));
    *pb++ = payload;
    *pb++ = 0;
    *pb++ = execute;
    return pb;
}

uint32_t *mc__write_sem_acquire(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint32_t payload) {
    return write_sem(pb, subch, sema_va, payload,
                     DRF_DEF(C86F, _SEM_EXECUTE, _OPERATION, _ACQ_CIRC_GEQ) |
                         DRF_DEF(C86F, _SEM_EXECUTE, _ACQUIRE_SWITCH_TSG, _EN) |
                         DRF_DEF(C86F, _SEM_EXECUTE, _PAYLOAD_SIZE, _32BIT));
}

uint32_t *mc__write_sem_release(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint32_t payload) {
    return write_sem(pb, subch, sema_va, payload,
                     DRF_DEF(C86F, _SEM_EXECUTE, _OPERATION, _RELEASE) |
                         DRF_DEF(C56F, _SEM_EXECUTE, _RELEASE_WFI, _EN) |
                         DRF_DEF(C86F, _SEM_EXECUTE, _PAYLOAD_SIZE, _32BIT) |
                         DRF_DEF(C86F, _SEM_EXECUTE, _RELEASE_TIMESTAMP, _DIS));
}

/* The same five registers with a 64-bit payload: the high word is the payload's. */
static uint32_t *write_sem64(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint64_t payload,
                             uint32_t execute) {
    assert((sema_va >> 40) == 0); /* as write_sem */
    *pb++ = INCR_HEADER_SUB(NVC86F_SEM_ADDR_LO, 5, subch);
    *pb++ = DRF_NUM(C86F, _SEM_ADDR_LO, _OFFSET, (NvU32)(sema_va >> 2));
    *pb++ = DRF_NUM(C86F, _SEM_ADDR_HI, _OFFSET, (NvU32)(sema_va >> 32));
    *pb++ = (NvU32)payload;
    *pb++ = (NvU32)(payload >> 32);
    *pb++ = execute;
    return pb;
}

/* The four MEM_OP registers of a MEMBAR, as libcuda's write-value ops begin
 * with (MEM_OP_D 0x28000000: OPERATION MEMBAR in clc86f.h). */
uint32_t *mc__write_membar(uint32_t *pb, uint32_t subch) {
    *pb++ = INCR_HEADER_SUB(NVC86F_MEM_OP_A, 4, subch);
    *pb++ = 0;
    *pb++ = 0;
    *pb++ = 0;
    *pb++ = DRF_DEF(C86F, _MEM_OP_D, _OPERATION, _MEMBAR);
    return pb;
}

uint32_t *mc__write_sem_value(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint64_t value,
                              bool wide) {
    /* No WFI: libcuda's write-value release is a bare RELEASE (0x1, 0x1000001). */
    return write_sem64(pb, subch, sema_va, value,
                       DRF_DEF(C86F, _SEM_EXECUTE, _OPERATION, _RELEASE) |
                           (wide ? DRF_DEF(C56F, _SEM_EXECUTE, _PAYLOAD_SIZE, _64BIT)
                                 : DRF_DEF(C86F, _SEM_EXECUTE, _PAYLOAD_SIZE, _32BIT)));
}

/* The acquire operations of the C56F class (its header names them; clc86f.h
 * defines only ACQUIRE and ACQ_CIRC_GEQ, with the same encodings). */
uint32_t *mc__write_sem_wait(uint32_t *pb, uint32_t subch, uint64_t sema_va, uint64_t value,
                             bool wide, enum mc_sem_cond cond) {
    uint32_t op;

    switch (cond) {
    case MC_SEM_EQ:
        op = DRF_DEF(C86F, _SEM_EXECUTE, _OPERATION, _ACQUIRE);
        break;
    case MC_SEM_GEQ:
        op = DRF_DEF(C86F, _SEM_EXECUTE, _OPERATION, _ACQ_CIRC_GEQ);
        break;
    case MC_SEM_AND:
        op = DRF_DEF(C56F, _SEM_EXECUTE, _OPERATION, _ACQ_AND);
        break;
    case MC_SEM_NOR:
        op = DRF_DEF(C56F, _SEM_EXECUTE, _OPERATION, _ACQ_NOR);
        break;
    default:
        op = DRF_DEF(C86F, _SEM_EXECUTE, _OPERATION, _ACQUIRE);
        break;
    }

    return write_sem64(pb, subch, sema_va, value,
                       op | DRF_DEF(C86F, _SEM_EXECUTE, _ACQUIRE_SWITCH_TSG, _EN) |
                           (wide ? DRF_DEF(C56F, _SEM_EXECUTE, _PAYLOAD_SIZE, _64BIT)
                                 : DRF_DEF(C86F, _SEM_EXECUTE, _PAYLOAD_SIZE, _32BIT)));
}

uint32_t *mc__write_sem_timestamp(uint32_t *pb, uint32_t subch, uint64_t sema_va) {
    return write_sem64(pb, subch, sema_va, 0,
                       DRF_DEF(C86F, _SEM_EXECUTE, _OPERATION, _RELEASE) |
                           DRF_DEF(C56F, _SEM_EXECUTE, _RELEASE_WFI, _EN) |
                           DRF_DEF(C86F, _SEM_EXECUTE, _PAYLOAD_SIZE, _32BIT) |
                           DRF_DEF(C86F, _SEM_EXECUTE, _RELEASE_TIMESTAMP, _EN));
}

/* ── Compute method stream ────────────────────────────────────────────────
 *
 * Same header encoding as the CE side, pinned to the compute subchannel.
 *
 * The methods below are named NVC7C0_* (AMPERE_COMPUTE_B) even though the
 * object bound to the subchannel is HOPPER_COMPUTE_A (0xCBC0): the compute
 * class id and the method dialect it is driven with are independent axes, and
 * Hopper inherits the Ampere-B dialect.  hal/method_abi.h asserts that Ada and
 * Blackwell agree on these addresses too.
 */
#define INCR_HEADER_COMPUTE(method, count)                                                         \
    INCR_HEADER_SUB((method), (count), NVA06F_SUBCHANNEL_COMPUTE)

/* The same header for a method that takes every data word itself
 * (NVC36F_DMA_NONINCR), as LOAD_INLINE_DATA does. */
#define NONINCR_HEADER_COMPUTE(method, count)                                                      \
    (DRF_DEF(C36F, _DMA_NONINCR, _OPCODE, _VALUE) | DRF_NUM(C36F, _DMA_NONINCR, _COUNT, (count)) | \
     DRF_NUM(C36F, _DMA_NONINCR, _SUBCHANNEL, NVA06F_SUBCHANNEL_COMPUTE) |                         \
     DRF_NUM(C36F, _DMA_NONINCR, _ADDRESS, (method) >> 2))

/* Release `payload` at `sema_va` once the compute engine's earlier work is
 * done: a 4-method incr write, A = offset upper, B = offset lower, C =
 * payload, D = control word. */
static uint32_t *write_report(uint32_t *pb, uint64_t sema_va, uint32_t payload) {
    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_SET_REPORT_SEMAPHORE_A, 4);
    *pb++ = DRF_NUM(C7C0, _SET_REPORT_SEMAPHORE_A, _OFFSET_UPPER, (NvU32)(sema_va >> 32));
    *pb++ = (NvU32)sema_va;
    *pb++ = payload;
    *pb++ = DRF_DEF(C7C0, _SET_REPORT_SEMAPHORE_D, _OPERATION, _RELEASE) |
            DRF_DEF(C7C0, _SET_REPORT_SEMAPHORE_D, _STRUCTURE_SIZE, _ONE_WORD) |
            DRF_DEF(C7C0, _SET_REPORT_SEMAPHORE_D, _FLUSH_DISABLE, _FALSE);
    return pb;
}

/* Per-channel one-time setup, modelled on Mesa NVK's
 * `nvk_push_dispatch_state_init` (vulkan/nvk_cmd_dispatch.c:31-89) +
 * `nvk_cmd_buffer_begin_compute` (same file:99-115).  NVK proves that
 * launching a Hopper compute kernel does NOT require the libcuda-only
 * MME bytecode burst, the SET_CWD_REF_COUNTER ramp, the SET_SPA_VERSION
 * / SET_QMD_VERSION / SET_RESERVED_SW_METHOD07 / SET_VALID_SPAN_OVERFLOW
 * methods, or the texture-pool methods.
 *
 * The minimal NVK-style setup is:
 *   - SET_OBJECT(HOPPER_COMPUTE_A)
 *   - INVALIDATE_SKED_CACHES                        (clear stale QMD cache)
 *   - INVALIDATE_SAMPLER_CACHE_NO_WFI(LINES_ALL=0)
 *   - INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI(LINES_ALL=0)
 *   - SET_SHADER_SHARED_MEMORY_WINDOW_A/B and SET_SHADER_LOCAL_MEMORY_WINDOW_A/B
 *       at the caller's windows.  Every GPU VA inside a window is intercepted
 *       as shared or local memory by the SM front-end and never reaches the
 *       GMMU as a global access, so no allocation may sit there: 16 MiB wide
 *       on Ampere (measured on the A2), 4 GiB wide and 4 GiB-aligned on Hopper,
 *       which requires the shared window NON-ZERO.  The UVM VA space's windows
 *       are mc_driver_init's reservation (gpu/init.c); the carriers keep their
 *       own (experimental/ext.h).
 */
uint32_t *mc__compute_write_setup(const mc_arch_desc_t *arch, uint64_t lmem_window,
                                  uint64_t smem_window, uint32_t *pb) {
    *pb++ = INCR_HEADER_COMPUTE(NVC86F_SET_OBJECT, 1);
    *pb++ = arch->cls.compute;

    /* INVALIDATE_SKED_CACHES (no payload bits matter — V=0 means
     * "invalidate now"; NVK passes 0). */
    *pb++ = INCR_HEADER_COMPUTE(NVC6C0_INVALIDATE_SKED_CACHES, 1);
    *pb++ = 0;

    *pb++ = INCR_HEADER_COMPUTE(NVC6C0_INVALIDATE_SAMPLER_CACHE_NO_WFI, 1);
    *pb++ = NVC6C0_INVALIDATE_SAMPLER_CACHE_NO_WFI_LINES_ALL;

    *pb++ = INCR_HEADER_COMPUTE(NVC6C0_INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI, 1);
    *pb++ = NVC6C0_INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI_LINES_ALL;

    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_SET_SHADER_SHARED_MEMORY_WINDOW_A, 2);
    *pb++ = (NvU32)(smem_window >> 32);
    *pb++ = (NvU32)(smem_window & 0xffffffffu);

    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_SET_SHADER_LOCAL_MEMORY_WINDOW_A, 2);
    *pb++ = (NvU32)(lmem_window >> 32);
    *pb++ = (NvU32)(lmem_window & 0xffffffffu);

    return pb;
}

uint32_t *mc__compute_write_invalidate_code([[maybe_unused]] const mc_arch_desc_t *arch,
                                            uint32_t *pb) {
    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_INVALIDATE_SHADER_CACHES_NO_WFI, 1);
    *pb++ = DRF_DEF(C7C0, _INVALIDATE_SHADER_CACHES_NO_WFI, _INSTRUCTION, _TRUE);
    return pb;
}

/* Submit one QMD via SEND_PCAS_A.  The setup methods above have already been
 * emitted on the channel once (its caller records that), so this builder
 * does not repeat SET_OBJECT.  NVK's launch path also does not re-emit it
 * per-dispatch (vulkan/nvk_cmd_dispatch.c:328-340 / 387-401).
 *
 * See the header for why `invalidate_caches` is a caller decision rather than
 * something this builder does unconditionally.
 */
uint32_t *mc__compute_write_launch([[maybe_unused]] const mc_arch_desc_t *arch, uint32_t *pb,
                                   uint64_t qmd_gpu_va, uint64_t sema_va, uint32_t sema_payload,
                                   bool invalidate_caches) {
    if (invalidate_caches) {
        /* The SM front-end's constant cache holds prior CB0 reads keyed by GPU
         * VA.  Reusing one CB0 GPU VA across launches and patching its contents
         * per-call returns stale bytes unless explicitly invalidated.
         *
         * NO_WFI variant: don't stall the engine waiting for inflight compute to
         * drain.  We're at the start of a new launch; nothing is inflight on this
         * channel because the prior launch already fired its release sema before
         * the caller polled it. */
        *pb++ = INCR_HEADER_COMPUTE(NVC7C0_INVALIDATE_SHADER_CACHES_NO_WFI, 1);
        *pb++ = DRF_DEF(C7C0, _INVALIDATE_SHADER_CACHES_NO_WFI, _CONSTANT, _TRUE) |
                DRF_DEF(C7C0, _INVALIDATE_SHADER_CACHES_NO_WFI, _GLOBAL_DATA, _TRUE);
    }

    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_SEND_PCAS_A, 1);
    *pb++ = (NvU32)(qmd_gpu_va >> 8);

    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_SEND_SIGNALING_PCAS2_B, 1);
    /* SCHEDULE | <bit 3>; verified working
     * on H100.  NVK uses
     * PCAS_ACTION_INVALIDATE_COPY_SCHEDULE
     * (= 0x3) which also works on this
     * driver. */
    *pb++ = 0x0000000a;

    /* SEND_PCAS only queues the grid, and the report semaphore below has no
     * field that waits for it: without this the release lands while the grid
     * still runs, and a copy ordered behind it reads the kernel's output
     * before it is written.  Measured on an A2: a kernel's store to host
     * memory was not visible when its semaphore had fired.  It also keeps
     * kernels on one channel in order, as CUDA keeps them on one stream. */
    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_WAIT_FOR_IDLE, 1);
    *pb++ = 0;

    /* Release semaphore after the kernel completes. */
    return write_report(pb, sema_va, sema_payload);
}

uint32_t *mc__compute_write_inline([[maybe_unused]] const mc_arch_desc_t *arch, uint32_t *pb,
                                   uint64_t dst_va, const void *src, uint32_t n, uint64_t sema_va,
                                   uint32_t sema_payload) {
    uint32_t words = (n + 3) / 4;

    MC_CHECK(n != 0 && n <= MC_INLINE_COPY_MAX, "inline write of %u bytes", n);

    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_LINE_LENGTH_IN, 2);
    *pb++ = n;
    *pb++ = 1;
    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_OFFSET_OUT_UPPER, 2);
    *pb++ = DRF_NUM(C7C0, _OFFSET_OUT_UPPER, _VALUE, (NvU32)(dst_va >> 32));
    *pb++ = (NvU32)dst_va;
    *pb++ = INCR_HEADER_COMPUTE(NVC7C0_LAUNCH_DMA, 1);
    *pb++ = DRF_DEF(C7C0, _LAUNCH_DMA, _DST_MEMORY_LAYOUT, _PITCH) |
            DRF_DEF(C7C0, _LAUNCH_DMA, _COMPLETION_TYPE, _FLUSH_DISABLE) |
            DRF_DEF(C7C0, _LAUNCH_DMA, _SYSMEMBAR_DISABLE, _TRUE);
    *pb++ = NONINCR_HEADER_COMPUTE(NVC7C0_LOAD_INLINE_DATA, words);
    pb[words - 1] = 0; /* the last word's bytes past n */
    memcpy(pb, src, n);
    pb += words;
    return write_report(pb, sema_va, sema_payload);
}
