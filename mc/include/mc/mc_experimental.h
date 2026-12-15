/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_experimental.h — research entrypoints.
 *
 * These are chain-of-evidence demonstrations for particular paths the library
 * can drive: a copy engine writing a doorbell register, an SM thread writing
 * one, an SM thread authoring an entire channel submission.  They exist to
 * establish that something is possible and to keep it working, not to be
 * built on.
 *
 * Nothing here is covered by the stability the rest of the API implies.
 * Signatures may change, entrypoints may be withdrawn, and a build with
 * -DMC_ENABLE_EXPERIMENTAL=OFF does not contain them at all.  Every one of them
 * also depends on GPU capabilities that are absent on some supported
 * architectures -- Ampere and Ada have no BAR1 usermode aperture, so no
 * doorbell PTE, so none of the doorbell paths -- which is why each names the
 * feature to check with mc_feature_supported() before calling.
 */
#ifndef MC_EXPERIMENTAL_H
#define MC_EXPERIMENTAL_H

/* Checks the VALUE, not just definedness: a build that explicitly sets
 * MC_ENABLE_EXPERIMENTAL=0 has no such entrypoints to declare. */
#if !defined(MC_ENABLE_EXPERIMENTAL) || !MC_ENABLE_EXPERIMENTAL
#error "mc_experimental.h is not part of libmc's stable API. \
Define MC_ENABLE_EXPERIMENTAL to opt in, and note that these entrypoints \
may change or disappear in any revision."
#endif

#include <mc/mc.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The research paths' own statuses, among mc_types.h's libmc-only ones. */
/* no progress for MC_TIMEOUT_MS (2 s) */
#define MC_ETIMEOUT ((mc_status_t)1000)
/* the compute kernel exited but the SM-authored CE submission on the victim
 * channel did not commit (PBDMA wedged, malformed pushbuffer, etc.) */
#define MC_EHANG ((mc_status_t)1002)

/* The research features, numbered from 32 apart from mc_types.h's stable
 * ones.  Query them with mc_feature_supported as any other; a build without
 * the research paths has none of them. */
#define MC_FEAT_CARRIER_SYSMEM ((mc_feature_t)32)   /* the sysmem carrier VA space             */
#define MC_FEAT_CARRIER_FB ((mc_feature_t)33)       /* the FB carrier VA space (needs BAR1)    */
#define MC_FEAT_COMPUTE_LAUNCH ((mc_feature_t)34)   /* the embedded kernels' compute launches  */
#define MC_FEAT_XFER_SM ((mc_feature_t)35)          /* mc_memcpy_sm                            */
#define MC_FEAT_CE_DOORBELL_RING ((mc_feature_t)36) /* GPU-issued doorbell writes (needs BAR1) */

/* A context's VA spaces.  MC_VAS_UVM is the one every stable call works in;
 * the carriers are the research paths' own, for mc_carrier_malloc_* below.
 *
 *   MC_VAS_UVM             — the GPU's UVM-managed VAS, IS_EXTERNALLY_OWNED,
 *                            where every mc_malloc_* allocation and every
 *                            stream lives.  For host allocs the CPU and GPU
 *                            VAs are equal (Paper F1).  Not a carrier: the
 *                            mc_carrier_* calls refuse it.
 *   MC_VAS_SYSMEM_CARRIER  — Non-UVM FERMI_VASPACE_A wrapping a
 *                            per-resource NV50_MEMORY_VIRTUAL carriers,
 *                            channel resources (PB/GPFIFO/USERD/sema)
 *                            in sysmem.  Reachable from the carrier's
 *                            DMA + compute channels.  For host allocs
 *                            the CPU VA is kernel-chosen and NOT equal
 *                            to the GPU VA — use mc_carrier_gpu_va() to
 *                            recover the GPU VA when an external
 *                            primitive needs the raw GPU address
 *                            (mc_carrier_memcpy itself does this
 *                            translation).
 *   MC_VAS_FB_CARRIER      — Sibling carrier whose own channel
 *                            resources (PB/GPFIFO/USERD/sema) live in
 *                            FB vidmem with BAR1-aliased CPU mappings
 *                            for host bring-up + diagnostics.  Holds
 *                            its own BAR1 doorbell PTE and three
 *                            channels (HOST_DMA, SM_VICTIM_DMA,
 *                            COMPUTE).  Operational on H100 PCIe:
 *                            mc_memcpy_sm on this VAS
 *                            keeps every byte of the submission
 *                            protocol as FB↔GPU-L2 traffic with only
 *                            the doorbell ring as a PCIe MWr.  The
 *                            release semaphore stays sysmem-resident
 *                            even here — the victim DMA channel owns
 *                            a dedicated sysmem sema cell that the
 *                            host polls directly, because spinning on
 *                            an FB cell would make every poll a PCIe
 *                            read competing with the transfer it is
 *                            waiting on.  Same CPU/GPU-VA contract as
 *                            MC_VAS_SYSMEM_CARRIER for user buffers.
 *
 * The research paths index their per-VAS state by it (MC_VAS_COUNT). */
typedef enum {
    MC_VAS_UVM = 0,
    MC_VAS_SYSMEM_CARRIER = 1,
    MC_VAS_FB_CARRIER = 2,
} mc_vas_t;

#define MC_VAS_COUNT 3

/* Doorbell-write demo: submit a CE LAUNCH_DMA on the DMA channel
 * (whose non-UVM VAS holds a BAR1 doorbell PTE) that copies 4 bytes
 * from a sysmem cell into the BAR1 doorbell page at +0x90.  The cell
 * is pre-filled with `token`, so the GPU's CE engine — not the host —
 * issues the MMIO write that lands on the doorbell.
 *
 * Verification is the release semaphore, not the kernel watchpoint.  The
 * watchpoint is an x86 hardware breakpoint on the diverted userspace
 * mapping, so it only sees *CPU* writes to the doorbell; a CE-issued MMIO
 * write reaches BAR1 without the CPU touching it and is invisible there by
 * construction.  What proves the write happened is that the CE ran the
 * pushbuffer to completion: this call returns MC_OK only once the
 * CE-emitted release semaphore has fired.
 *
 * Synchronous: returns only after that semaphore fires (or MC_ETIMEOUT
 * after TIMEOUT_MS).
 *
 * `token` is the value the GPU writes to the doorbell.  0xDEADBEEF is
 * a safe choice: it's not a valid Hopper work-submit-token, so PBDMA
 * looks up its (chid, runlist) decoding, finds nothing, and silently
 * drops.  Note the kernel watchpoint does NOT see this write: the store
 * is issued by the GPU's Copy Engine, and an x86 debug register traps
 * only CPU accesses.  What proves the write happened is the demo's own
 * release semaphore. */
MC_API mc_status_t mc_dbell_demo_ring(mc_ctx_t *ctx, uint32_t token);

/* End-to-end-verifiable copy whose UVM-channel doorbell ring is
 * issued by the GPU itself, not the host.  Direction is inferred from
 * the alloc table: pass any matched (host, device) pair returned by
 * mc_malloc_* on this context (the primary channel is the default
 * stream's copy channel); a carrier pointer is MC_EINVAL.
 *
 * Sequence (D2H phrasing; H2D swaps src/dst at the LAUNCH_DMA level
 * but the rest is identical):
 *   1. Arm the UVM channel: build a CE pushbuffer at its pb_cpu
 *      (src→dst via OFFSET_IN/OFFSET_OUT), write the GPFIFO entry,
 *      advance USERD GPPut.  DO NOT ring the UVM channel's
 *      vf_doorbell.
 *   2. Build a tiny pushbuffer on the DMA channel that copies the
 *      UVM channel's work_submit_token (pre-filled into a sysmem
 *      token cell mapped into the DMA channel's VAS) to
 *      dbell_gpu_va + 0x90 — i.e. the BAR1 USERMODE_A doorbell as
 *      seen by the DMA channel's GPU MMU.
 *   3. Ring the DMA channel's doorbell from the host.  PBDMA wakes
 *      the DMA channel, its CE writes 4 bytes to BAR1 doorbell,
 *      which (on real hardware) wakes the UVM channel's PBDMA,
 *      which runs the queued copy, which fires the UVM channel's
 *      release semaphore.
 *   4. Poll the DMA channel's sema (CE op finished) then the UVM
 *      channel's sema (bytes flushed through PCIe per
 *      LAUNCH_DMA_FLUSH_ENABLE=TRUE).
 *
 * Verification (D2H): the host buffer contains the bytes from the
 * device buffer iff the UVM channel's doorbell got rung.  The host
 * did not ring it.  Only possible source of the ring is the DMA
 * channel's CE-emitted MMIO write reaching real BAR1.  Comparing
 * the host buffer vs. expected bytes is therefore direct proof —
 * outside libcuda, outside the watchpoint shadow path, just CPU
 * loads from sysmem.
 *
 * Verification (H2D): the device buffer contains the bytes from the
 * host buffer iff the UVM channel's doorbell got rung.  The CPU
 * cannot read the device buffer directly, so the natural follow-up
 * is an *untimed* mc_memcpy read-back into a scratch
 * host buffer; the same chain-of-evidence argument then applies to
 * those readback bytes.
 *
 * Returns MC_OK on full chain success, MC_ETIMEOUT if either sema
 * doesn't fire within TIMEOUT_MS, MC_EINVAL on invalid inputs (NULL,
 * unknown pointers, mismatched VAS, non-UVM VAS, undersized buffer). */
MC_API mc_status_t mc_memcpy_gpu_doorbell_ce(mc_ctx_t *ctx, void *dst, const void *src, size_t n);

/* Submit a HOPPER_COMPUTE_A kernel launch on the compute channel
 * (which cohabits the DMA channel's non-UVM VAS).  The launched
 * kernel is the embedded mc_doorbell_kernel:
 *
 *   __global__ void mc_doorbell_kernel(volatile uint32_t *dst,
 *                                       uint32_t token)
 *   { *dst = token; }
 *
 * `dst_gpu_va` must be valid in the carrier VAS (i.e. allocated and
 * DMA-mapped through it).  Two intended call patterns:
 *
 *   - sysmem cell: pass the GPU VA of any DMA-mapped sysmem region.
 *     The host can read the cell back directly to verify the SM
 *     thread ran.
 *
 *   - BAR1 doorbell: pass `dbell_gpu_va + 0x90` so the SM thread
 *     issues an MMIO write to the H100's BAR1 doorbell register.
 *     Verifying this reached real BAR1 requires the chain-of-evidence
 *     pattern; see mc_memcpy_gpu_doorbell_sm.
 *
 * Synchronous: returns only after the kernel's release semaphore
 * fires (or MC_ETIMEOUT after MC_TIMEOUT_MS = 2 s).
 *
 * The first call also submits a one-time per-channel setup
 * pushbuffer (SET_OBJECT(HOPPER_COMPUTE_A), cache invalidates,
 * SHADER_*_MEMORY_WINDOW), built NVK-style — see
 * mc_write_compute_setup_methods.  Subsequent calls skip the setup. */
MC_API mc_status_t mc_compute_doorbell_kernel(mc_ctx_t *ctx, uint64_t dst_gpu_va, uint32_t token);

/* Expose a small, GPU-MMU-mapped scratch dword that lives in the
 * compute channel's VAS — useful as the `dst` for a host-visible
 * mc_compute_doorbell_kernel run.  Caller gets a host-readable CPU
 * pointer + the matching GPU VA the SM thread will dereference.  The
 * scratch lives for the lifetime of the mc_ctx and is not
 * refcounted — used as a one-shot test cell.
 *
 * Backed by a dedicated BAR1-aliased vidmem allocation (one RM hMemory,
 * one GPU MMU PTE) mapped into the carrier VAS during mc_init and
 * freed by mc_fini.  The returned pointer/VA target a dword in the
 * middle of the region, so callers can also write a few sentinel
 * dwords on either side of the target without touching unrelated
 * memory. */
MC_API mc_status_t mc_compute_get_scratch(mc_ctx_t *ctx, volatile uint32_t **cpu_ptr,
                                          uint64_t *gpu_va);

/* End-to-end-verifiable copy whose UVM-channel doorbell is rung by
 * an SM thread of a HOPPER_COMPUTE_A kernel — the GPU compute engine
 * itself, with no copy engine in the loop.  Direction is inferred
 * from the alloc table: pass any matched (host, device) pair
 * returned by mc_malloc_* on this context; a carrier pointer is
 * MC_EINVAL.
 *
 * Identical contract and verification framing as
 * mc_memcpy_gpu_doorbell_ce, but the doorbell write is issued by the
 * compute kernel's STG.E.SYS to dbell_gpu_va + 0x90 instead of by a
 * DMA-channel CE LAUNCH_DMA op.
 *
 * Sequence:
 *   1. Arm the UVM channel: build a CE pushbuffer at its pb_cpu
 *      (src→dst), write the GPFIFO entry, advance USERD GPPut.  DO
 *      NOT ring the UVM channel's vf_doorbell.
 *   2. Launch mc_compute_doorbell_kernel(ctx, dbell_gpu_va + 0x90,
 *                                         uvm_work_submit_token).
 *      A single SM thread runs `*p = token` — that store is a 4-byte
 *      MMIO write to BAR1's USERMODE_A VF_DOORBELL.
 *   3. Compute kernel's release semaphore fires (kernel exited; STG
 *      flushed through L2 to BAR1).
 *   4. Poll the UVM channel's sema (bytes flushed).
 *
 * Verification (D2H): the host buffer contains the bytes from the
 * device buffer iff the UVM channel's doorbell got rung.  The host
 * did NOT ring it.  No CE was used to ring it either.  The only
 * remaining possible source of the ring is the SM thread's MMIO
 * store.  Comparing the host buffer vs. expected bytes is proof —
 * no copy engine, no host doorbell, just a compute kernel writing
 * to BAR1.
 *
 * Verification (H2D): same caveat as mc_memcpy_gpu_doorbell_ce — the
 * load lands in the device buffer; verify by an *untimed*
 * mc_memcpy read-back into a scratch host buffer.
 *
 * Returns MC_OK on full chain success, MC_ETIMEOUT if either sema
 * doesn't fire within MC_TIMEOUT_MS, MC_EINVAL on invalid inputs. */
MC_API mc_status_t mc_memcpy_gpu_doorbell_sm(mc_ctx_t *ctx, void *dst, const void *src, size_t n);

/* mc_memcpy with the submission authored by the GPU: a single SM thread of the
 * sm_owner kernel writes the entire submission (pushbuffer + GPFIFO entry +
 * USERD GPPut + BAR1 doorbell) from device code, and PBDMA on the victim DMA
 * channel wakes and runs the copy.  The result is bit-identical to mc_memcpy's.
 * Both pointers must come from mc_carrier_malloc_* in one carrier VAS
 * (MC_VAS_SYSMEM_CARRIER or MC_VAS_FB_CARRIER): the kernel only addresses
 * carrier GPU VAs.  The
 * FB-carrier variant keeps PB / GPFIFO / USERD in HBM, so the SM's submission
 * writes never cross PCIe; the only MMIO is the doorbell at the end.  The
 * release semaphore stays in sysmem either way: it is the cell the host polls.
 * Requires MC_FEAT_XFER_SM.
 *
 *   MC_EINVAL       — as mc_carrier_memcpy.
 *   MC_EUNSUPPORTED — MC_FEAT_XFER_SM is absent.
 *   MC_ETIMEOUT     — the kernel did not exit within MC_TIMEOUT_MS.
 *   MC_EHANG        — the kernel exited but the copy never released its
 *                     semaphore. */
MC_API mc_status_t mc_memcpy_sm(mc_ctx_t *ctx, const void *dst, const void *src, size_t n);

/* ── Carrier memory ──────────────────────────────────────────────────────
 *
 * A carrier is a VA space of the context's own, outside UVM, whose channels
 * the research paths drive from the GPU: MC_VAS_SYSMEM_CARRIER with
 * MC_FEAT_CARRIER_SYSMEM, MC_VAS_FB_CARRIER with MC_FEAT_CARRIER_FB.  RM picks
 * each mapping's GPU VA there, so a carrier host buffer's CPU VA differs from
 * its GPU VA.  libcuda has no equivalent; the stable calls (mc_free,
 * mc_memcpy, mc_gpu_va, the pointer queries) do not know carrier pointers. */

/* Device memory in carrier `vas`: whole pages of vidmem, the returned pointer
 * the GPU VA cast to void *.  Host memory in carrier `vas`: whole pages of
 * sysmem, cached or (_wc) write-combined, the returned pointer a CPU VA.
 * MC_EINVAL for n == 0, n above 4 GiB - 1, a NULL out_ptr or a `vas` that is
 * not a carrier; MC_EUNSUPPORTED for a carrier this context did not bring up;
 * MC_EALLOC when the memory cannot be had.  *out_ptr is NULL on failure.
 * Release with mc_carrier_free. */
MC_API mc_status_t mc_carrier_malloc_device(mc_ctx_t *ctx, mc_vas_t vas, size_t n, void **out_ptr);
MC_API mc_status_t mc_carrier_malloc_host(mc_ctx_t *ctx, mc_vas_t vas, size_t n, void **out_ptr);
MC_API mc_status_t mc_carrier_malloc_host_wc(mc_ctx_t *ctx, mc_vas_t vas, size_t n, void **out_ptr);

/* Free a pointer an mc_carrier_malloc_* call returned, once the context's
 * queued work is done.  NULL is MC_OK; any other pointer is MC_EINVAL. */
MC_API mc_status_t mc_carrier_free(mc_ctx_t *ctx, void *p);

/* The GPU VA behind a carrier pointer, anywhere inside its allocation, in
 * *out_gpu_va.  MC_EINVAL for any other pointer, with *out_gpu_va zero. */
MC_API mc_status_t mc_carrier_gpu_va(mc_ctx_t *ctx, const void *p, uint64_t *out_gpu_va);

/* Copy `n` bytes between two carrier pointers of one carrier, on that
 * carrier's host-authored copy channel, outside any stream.  mc_carrier_memcpy
 * waits for the copy, and for every copy queued before it on that carrier;
 * mc_carrier_memcpy_async returns once it is queued.  mc_carrier_free, mc_free
 * and mc_fini wait for every queued copy; no stream does.
 *   MC_EINVAL       — n == 0 or above 4 GiB - 1; a pointer in no carrier
 *                     allocation; two carriers; or a run past the buffer.
 *   MC_EUNSUPPORTED — the carrier has no copy channel. */
MC_API mc_status_t mc_carrier_memcpy(mc_ctx_t *ctx, void *dst, const void *src, size_t n);
MC_API mc_status_t mc_carrier_memcpy_async(mc_ctx_t *ctx, void *dst, const void *src, size_t n);

/* The FERMI_VASPACE_A handle of carrier `vas` in *out_handle: 0 if it was not
 * brought up.  MC_EINVAL for a NULL context or out_handle, or a `vas` that is
 * not a carrier. */
MC_API mc_status_t mc_carrier_rm_vaspace(const mc_ctx_t *ctx, mc_vas_t vas, uint32_t *out_handle);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_EXPERIMENTAL_H */
