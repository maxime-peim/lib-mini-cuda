/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * hal/arch.h — the per-architecture descriptor.
 *
 * What belongs here
 * -----------------
 * Data, and only data: class ids, layout offsets, alignments, capability
 * bits.  Measured against the pinned headers, the overwhelming majority of
 * what differs between the architectures libmc targets is exactly that --
 * substituting a number, not running different code.  Keeping it as a plain
 * const struct means two backends can be diffed by eye and validated by a
 * host-only test with no GPU present.
 *
 * Behaviour that genuinely differs -- an allocation whose parameter struct
 * has a different *shape*, a QMD whose bit layout is a different version --
 * becomes a function pointer instead.  Resisting the urge to make everything
 * a hook is what keeps most backends nearly free.
 *
 * Capability bits vs. behaviour
 * ----------------------------
 * Where a class simply lacks something (Ampere's channel class has no
 * extended-base pushbuffer opcode; Blackwell's USERD publishes no GPGet),
 * that is a bool here consumed by shared code -- not a separate
 * implementation.  An arch-specific copy of a 40-line function that differs
 * in one branch is how backends silently drift apart.
 */
#ifndef MC_HAL_ARCH_H
#define MC_HAL_ARCH_H

#include <nvtypes.h>

#include <stddef.h>
#include <stdint.h>

/* Architecture family, as reported by NV2080_CTRL_CMD_MC_GET_ARCH_INFO.  The
 * descriptor names the family it describes; hal/detect.c matches it. */
typedef enum {
    MC_ARCH_UNKNOWN = 0,
    MC_ARCH_AMPERE,
    MC_ARCH_ADA,
    MC_ARCH_HOPPER,
    MC_ARCH_BLACKWELL,
} mc_arch_family_t;

/* RM class ids.  Every hClass libmc passes to NV_ESC_RM_ALLOC, plus the two
 * that appear as SET_OBJECT payloads in method streams. */
struct mc_arch_classes {
    NvU32 usermode;       /* HOPPER_USERMODE_A                            */
    NvU32 channel_gpfifo; /* HOPPER_CHANNEL_GPFIFO_A                      */
    NvU32 dma_copy;       /* HOPPER_DMA_COPY_A   (also SET_OBJECT)        */
    NvU32 compute;        /* HOPPER_COMPUTE_A    (also SET_OBJECT)        */
    NvU32 channel_group;  /* KEPLER_CHANNEL_GROUP_A — stable since Kepler */
    NvU32 vaspace;        /* FERMI_VASPACE_A     — stable since Fermi     */
    NvU32 virtual_memory; /* NV50_MEMORY_VIRTUAL — stable since NV50      */
};

/* Channel-control and aperture layout. */
struct mc_arch_layout {
    /* USERD slot size for this channel class, and the offset libmc places
     * USERD at inside its combined GPFIFO+USERD allocation.  The offset must
     * be a whole number of slots; the registry validates that. */
    NvU32 userd_slot_bytes;
    NvU32 userd_offset;

    /* Byte offset of the VF doorbell inside the mapped USERMODE window.
     *
     * NV_VIRTUAL_FUNCTION_DOORBELL is 0x30090 in the VF register block, and the
     * USERMODE window is anchored at that block's base (0x30000), so the
     * doorbell lands at 0x90 inside it.  On bare metal RM reaches the same
     * register at BAR0 + 0xBB0090, but the window and the register pick up the
     * same virtualRegPhysOffset, so +0x90 holds whichever BAR the window is
     * carved from.  Every backend states it, and tests/unit/mc_arch_desc_test.c
     * checks that they agree. */
    NvU32 vf_doorbell_offset;

    NvU64 usermode_window_bytes; /* VF register aperture size              */
    NvU64 big_page_bytes;        /* UVM big-page size; VA-pool alignment   */
    NvU64 vidmem_align_bytes;    /* NV_MEMORY_ALLOCATION_PARAMS.alignment  */
    NvU32 gpfifo_entries;        /* ring depth; power of two               */

    /* The shader memory windows.  A kernel's generic access inside one is
     * local or shared memory, never global, so no allocation may sit there.
     * libcuda reserves this much CPU VA, PROT_NONE, at cuInit and places both
     * windows inside (research cards/init/cuCtxCreate.md); mc_driver_init does
     * the same, with the reservation aligned to windows_align.  The local
     * window sits at lmem_window_offset; the shared one at the first
     * smem_window_align boundary at or past smem_window_offset, as libcuda
     * places Hopper's 4 GiB-aligned window in a reservation that is not. */
    NvU64 windows_bytes;
    NvU64 windows_align;
    NvU64 lmem_window_offset;
    NvU64 smem_window_offset;
    NvU64 smem_window_align;
};

/* Things a class either has or does not. */
struct mc_arch_caps {
    /* HOPPER_USERMODE_A and BLACKWELL_USERMODE_A take an optional
     * NV_HOPPER_USERMODE_A_PARAMS; VOLTA/TURING/AMPERE_USERMODE_A are
     * RS_NONE and must be allocated with nullptr parameters.  See
     * src/nvidia/src/kernel/rmapi/resource_list.h. */
    bool usermode_takes_params;

    /* Whether a BAR1-mapped usermode aperture can be requested at all.
     * False on Ampere and Ada, which have no bBar1Mapping concept -- and so
     * no BAR1 doorbell PTE, and therefore none of the SM-authored or
     * doorbell-ringing paths. */
    bool usermode_bar1_capable;

    /* Whether the channel class has GP_ENTRY0_PB_EXTENDED_BASE_OPERAND, and
     * so can address a pushbuffer at or above 2^40.  Present on
     * HOPPER/BLACKWELL_CHANNEL_GPFIFO_A, absent on AMPERE_CHANNEL_GPFIFO_A. */
    bool gpfifo_has_ext_base;

    /* Whether a channel's USERD must be allocated from vidmem rather than
     * sysmem, because the runlist entry cannot hold an arbitrary host
     * physical address.
     *
     * NV_RAMRL_ENTRY_CHAN_USERD_PTR_HI_HW holds the HIGH 32 bits of the USERD
     * physical address, and its width is architecture-specific:
     *
     *     ampere/ga100/dev_ram.h:28     (7+1*32):(0+1*32)   ->  8 bits, 2^40
     *     hopper/gh100/dev_ram.h:28    (19+1*32):(0+1*32)   -> 20 bits, 2^52
     *     blackwell/gb10b/dev_ram.h:28 (19+1*32):(0+1*32)   -> 20 bits, 2^52
     *
     * kchannelIsUserdAddrSizeValid_GA100 round-trips both halves through
     * SF_MASK and RM returns NV_ERR_INVALID_ADDRESS (0x1e) from the channel
     * allocation when the address does not fit.
     *
     * A host physical address routinely exceeds 2^40, so on Ampere sysmem is
     * not a safe home for USERD; vidmem is, because FB physical addresses are
     * GPU-local and start near zero.  Measured on an A100 (2026-08-26) with
     * the instrumented driver's fifo/userd_resolve record:
     *
     *     sysmem USERD  address_space=1  0x101b0174000 (1.007 TiB)  -> 0x1e
     *     vidmem USERD  address_space=2  0x000014202000 (322 MiB)   -> OK
     *
     * The sysmem case overshoots 2^40 by only ~6.9 GiB, so a host with less
     * RAM could land under the limit and work by luck -- which is why this is
     * a placement rule rather than something to detect at runtime.  libcuda
     * sidesteps it entirely by never putting USERD in sysmem: on the same box
     * all 20 of its channels shared one vidmem NV01_MEMORY_LOCAL_USER
     * allocation.  That is also the recipe channel/channel.c follows
     * (GPFIFO + USERD in FB, pushbuffer + semaphore in sysmem).
     *
     * Hopper and Blackwell can address the full 2^52 physical range from the
     * runlist entry, so their sysmem carrier needs no special handling and is
     * left exactly as it was. */
    bool userd_requires_vidmem;
};

/* Forward declaration: the ops table references the descriptor. */
typedef struct mc_arch_desc mc_arch_desc_t;

/* ── Behaviour that is not expressible as data ────────────────────────────
 *
 * Two kinds of hook, each justified by a specific divergence in the pinned headers
 * rather than by speculation:
 *
 *   alloc_usermode      HOPPER/BLACKWELL_USERMODE_A take an optional
 *                       NV_HOPPER_USERMODE_A_PARAMS; VOLTA/TURING/AMPERE are
 *                       RS_NONE and must be allocated with nullptr.  The
 *                       parameter struct's *shape* differs, so no amount of
 *                       data substitution covers it.
 *
 *   userd_*             USERD's layout belongs to the channel class.  Ampere
 *                       and Hopper agree (GPGet 0x88, GPPut 0x8c), but
 *                       BLACKWELL_CHANNEL_GPFIFO_A's Nvc96fControl publishes
 *                       GPPut and NO GPGet at all, so the getter is a try_
 *                       form and callers need a fallback.
 *
 * Everything else about an architecture is data -- see mc_arch_desc_t above.
 */
typedef struct {
    /* Allocate the USERMODE aperture object.  `bar1` requests the BAR1
     * mapping and is only meaningful where cap.usermode_bar1_capable. */
    NvHandle (*alloc_usermode)(int ctl_fd, const mc_arch_desc_t *arch, NvHandle root,
                               NvHandle subdevice, bool bar1);

    void (*userd_set_gpput)(void *userd, uint32_t value);
    uint32_t (*userd_get_gpput)(const void *userd);
    /* False when the class publishes no GPGet: BLACKWELL_CHANNEL_GPFIFO_A's
     * Nvc96fControl is GPPut-only, which is why progress polling has a
     * semaphore fallback.  A caller that treats a false return as "zero" has
     * no correct behaviour on Blackwell. */
    bool (*userd_try_get_gpget)(const void *userd, uint32_t *out_gpget);
} mc_arch_ops_t;

/* ── The SM ───────────────────────────────────────────────────────────────
 *
 * What a kernel launch needs to know about the SM itself, as data.
 *
 * `version` is the compute capability as nvcc spells it (86 for sm_86).  A
 * cubin's SASS runs on an SM of the same major version and an equal or
 * higher minor one, so this is what a loaded module is checked against.
 *
 * The shared-memory carve-outs and the warp limit are what the QMD's
 * SM_CONFIG_SHARED_MEM_SIZE fields are chosen from (hal/launch.c).  Values
 * from Mesa NVK's nouveau_device.c (init_shared_mem_sizes,
 * max_warps_per_mp_for_sm), which quotes NVIDIA's tuning guides. */
#define MC_SM_SMEM_SIZES_MAX 10

struct mc_arch_sm {
    uint8_t version;
    uint8_t max_warps;                      /* resident warps per SM */
    uint8_t smem_count;                     /* entries used in smem_kb */
    uint16_t smem_kb[MC_SM_SMEM_SIZES_MAX]; /* carve-outs, ascending, in KiB */
};

/* ── Compute (QMD) ────────────────────────────────────────────────────────
 *
 * The QMD is the structure SKED reads to launch a kernel, and its bit layout
 * is versioned: Hopper is V04, Ampere V03, Blackwell V05.  These are
 * different layouts rather than a field shuffle, so a backend supplies a
 * whole builder.
 *
 * The interface is the OPERATION, not the field setters.  libmc needs exactly
 * one thing from a QMD -- "launch this program with this grid, block and
 * shared memory, constant buffer 0 bound here" -- and the setters are an
 * internal decomposition of that.  Hooking at setter granularity would force
 * every backend to expose the same decomposition even where its QMD version
 * does not decompose the same way, and would multiply nine hooks by four
 * architectures for no gain.
 *
 * A nullptr compute pointer means the architecture has no compute support in
 * this build; compute-dependent features are unavailable rather than broken.
 */
/* One kernel launch, as the QMD needs it.  The three smem_config_* values
 * are the hardware encodings mc__smem_config (hal/launch.c) derives from
 * the shared-memory size and block shape; a launch with no shared memory
 * may leave them 0. */
struct mc_launch_desc {
    uint64_t prog_gpu_va;
    uint32_t register_count;
    uint32_t barrier_count;
    uint64_t cb0_gpu_va;
    uint32_t cb0_bytes; /* multiple of cbuf_align */
    uint32_t grid[3];
    uint32_t block[3];
    uint32_t shared_bytes;
    uint16_t smem_config_min;
    uint16_t smem_config_target;
    uint16_t smem_config_max;
};

typedef struct {
    uint32_t qmd_bytes;  /* size of a QMD image                          */
    uint32_t qmd_align;  /* required alignment of that image             */
    uint32_t cbuf_align; /* required alignment of a bound constant buffer */
    uint8_t version_major;
    uint8_t version_minor;

    /* Build a complete QMD for one launch.  `qmd` must be qmd_bytes long
     * and qmd_align-aligned. */
    void (*build_qmd)(uint8_t *qmd, const struct mc_launch_desc *launch);
} mc_compute_ops_t;

/* ── libmc's own kernels ──────────────────────────────────────────────────
 *
 * Cubins the context loads through the module loader, compiled for this
 * architecture's SM and committed (mc/arch/<arch>/<name>_cubin.h, regenerated
 * by the kernels target).  `copy` holds mc_copy_16, mc_copy_4 and mc_copy_1
 * (mc/stream/kernels/copy.cu); a null image means the build has none, and
 * device-to-device copies use the copy engine instead. */
struct mc_arch_kernels {
    const uint8_t *copy;
    size_t copy_bytes;
};

/* The descriptor proper. */
struct mc_arch_desc {
    const char *name; /* "hopper" — appears in log lines      */
    mc_arch_family_t family;

    /* How this backend is recognised, from NV2080_CTRL_CMD_MC_GET_ARCH_INFO.
     *
     * `rm_architecture` is the discriminator and must always be tested:
     * implementation values are namespaced PER ARCHITECTURE, so GA100, GH100,
     * AD100, GB100 and GB200 all report implementation 0.  Matching on an
     * implementation alone would claim four other architectures.
     *
     * `rm_impl_mask` narrows within an architecture: bit i set means
     * implementation i is accepted.  Zero means "any implementation of this
     * architecture", which is the right default -- rejecting an unlisted
     * implementation of an architecture we do support trades a working GPU
     * for no safety, since the class set is what actually matters and that is
     * verified separately against the device's class list. */
    NvU32 rm_architecture;
    NvU32 rm_impl_mask;

    struct mc_arch_classes cls;
    struct mc_arch_layout lay;
    struct mc_arch_caps cap;

    struct mc_arch_sm sm;

    const mc_arch_ops_t *ops;
    const mc_compute_ops_t *compute; /* nullptr: no compute support */
    struct mc_arch_kernels kernels;
};

/* Compiled-in backends.  Each is declared unconditionally -- a declaration
 * costs nothing -- while hal/registry.c decides membership from the
 * MC_HAVE_ARCH_<NAME> defines the build passes for whatever MC_ARCHS names. */
extern const mc_arch_desc_t mc_arch_ampere;       /* GA100 die   */
extern const mc_arch_desc_t mc_arch_ampere_ga10x; /* GA102-GA107 */
extern const mc_arch_desc_t mc_arch_ada;
extern const mc_arch_desc_t mc_arch_hopper;
extern const mc_arch_desc_t mc_arch_blackwell;

#endif /* MC_HAL_ARCH_H */
