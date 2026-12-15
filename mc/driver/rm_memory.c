/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/rm_memory.c — RM memory objects and their CPU and GPU mappings: vidmem
 * (NV01_MEMORY_LOCAL_USER), host system memory (NV01_MEMORY_SYSTEM through
 * NV_ESC_RM_ALLOC_MEMORY), OS descriptors over pages the process already owns,
 * the NV50_MEMORY_VIRTUAL carriers that map them into a VA space, and the CPU
 * mappings of any of them (NV_ESC_RM_MAP_MEMORY).  Each function is one escape
 * on one object; which VA or flags a caller wants is the caller's choice.
 */

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

/* Driver-release configuration (tools/nvidia_conftest.sh, force-included by
 * the build).  Without it every MC_NV_HAVE_* test would read as 0. */
#ifndef MC_NV_HAVE_CHANNEL_HANDLE_VASPACE
#error "libmc must be compiled with the generated mc_nv_config.h (see cmake/LibmcNvidia.cmake)"
#endif

#include "base/log.h"
#include "driver/devnode.h"
#include "driver/rm.h"

#include <alloc/alloc_channel.h> /* NV_CHANNEL_ALLOC_PARAMS */
#include <class/cl0000.h>        /* NV01_ROOT */
#include <class/cl003e.h>        /* NV01_MEMORY_SYSTEM */
#include <class/cl0040.h>        /* NV01_MEMORY_LOCAL_USER */
#include <class/cl0071.h>        /* NV01_MEMORY_SYSTEM_OS_DESCRIPTOR */
#include <class/cl503c.h>        /* NV50_THIRD_PARTY_P2P */
#include <class/cl50a0.h>        /* NV50_MEMORY_VIRTUAL */
#include <class/cl90f1.h>        /* FERMI_VASPACE_A */
#include <class/cla06c.h>        /* KEPLER_CHANNEL_GROUP_A */
#include <class/clb0b5sw.h>      /* NVB0B5_ALLOCATION_PARAMETERS */
#include <class/clc661.h>        /* HOPPER_USERMODE_A */
#include <class/clc86f.h>        /* HOPPER_CHANNEL_GPFIFO_A */
#include <class/clc8b5.h>        /* HOPPER_DMA_COPY_A */
#include <class/clcbc0.h>        /* HOPPER_COMPUTE_A */
#include <ctrl/ctrl0000/ctrl0000client.h>
#include <ctrl/ctrl0000/ctrl0000unix.h>
#include <ctrl/ctrl0080/ctrl0080gpu.h> /* GPU_GET_CLASSLIST_V2 */
#include <ctrl/ctrl2080/ctrl2080fb.h>  /* FB_GET_INFO_V2 */
#include <ctrl/ctrl2080/ctrl2080gpu.h>
#include <ctrl/ctrl2080/ctrl2080mc.h>  /* MC_GET_ARCH_INFO */
#include <ctrl/ctrl503c.h>             /* REGISTER_VIDMEM, REGISTER_VA_SPACE */
#include <ctrl/ctrla06f/ctrla06fgpfifo.h>
#include <ctrl/ctrlc36f.h>
#include <nv-ioctl-numa.h> /* NV_ESC_NUMA_INFO, nv_ioctl_numa_info_t */
#include <nv-ioctl-numbers.h>
#include <nv-ioctl.h>
#include <nv-unix-nvos-params-wrappers.h>
#include <nv_escape.h>
#include <nvos.h>

#define MCL_ENABLE_UNSTABLE_API 1
#include <mc/mcl.h> /* mcl_ioctl_status, the one ioctl status helper */

/*
 * Allocate GPU vidmem (HBM) using NV01_MEMORY_LOCAL_USER (class 0x40).
 *
 * Alloc params = NV_MEMORY_ALLOCATION_PARAMS (the flat struct in nvos.h,
 * NOT the legacy nested NVOS32_PARAMETERS).  RM writes the HBM physical
 * address back into mp.address on success; we stash it in *out_addr but
 * the channel/CE actually addresses vidmem via the GPU VA set up by UVM
 * on top of this handle.
 *
 * The flag bundle matches what libcuda sets for its 128-MiB device
 * buffers — ALLOW_NONCONTIGUOUS lets RM back the allocation with non-
 * contiguous physical pages; ALIGNMENT_FORCE pins mp.alignment;
 * MEMORY_HANDLE_PROVIDED tells RM we supply p.hObjectNew;
 * PERSISTENT_VIDMEM preserves the allocation across device reset.  A
 * single-flag deviation from the whole bundle measurably changed the
 * failure-rate distribution during debugging, so treat the bundle as
 * atomic.
 *
 * Parent MUST be the device handle (not the subdevice); HBM is
 * allocated at device granularity in the RM object tree.
 */
NV_STATUS mc__rm_alloc_vidmem(int ctl_fd, NvHandle root, NvHandle device, NvU64 size,
                              NvU64 alignment, NvHandle *out_handle, NvU64 *out_addr) {
    NV_MEMORY_ALLOCATION_PARAMS mp = {};
    NVOS64_PARAMETERS p = {};
    long r;

    mp.owner = root;
    mp.type = NVOS32_TYPE_IMAGE;
    mp.flags = NVOS32_ALLOC_FLAGS_IGNORE_BANK_PLACEMENT | NVOS32_ALLOC_FLAGS_MAP_NOT_REQUIRED |
               NVOS32_ALLOC_FLAGS_ALIGNMENT_FORCE | NVOS32_ALLOC_FLAGS_MEMORY_HANDLE_PROVIDED |
               NVOS32_ALLOC_FLAGS_PERSISTENT_VIDMEM;
    mp.attr = DRF_DEF(OS32, _ATTR, _LOCATION, _VIDMEM) |
              DRF_DEF(OS32, _ATTR, _PHYSICALITY, _ALLOW_NONCONTIGUOUS);
    mp.size = size;
    mp.alignment = alignment;

    p.hRoot = root;
    p.hObjectParent = device;
    p.hObjectNew = mc__rm_new_handle();
    p.hClass = NV01_MEMORY_LOCAL_USER;
    p.pAllocParms = (NvP64)(uintptr_t)&mp;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_ALLOC, NVOS64_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_alloc_vidmem failed: r=%ld status=0x%x", r, p.status);
        return mcl_ioctl_status(r, &p.status);
    }

    if (out_addr) {
        *out_addr = (NvU64)(NvUPtr)mp.address;
    }

    *out_handle = p.hObjectNew;
    return NV_OK;
}

/*
 * A device block: NV01_MEMORY_LOCAL_USER of `size` bytes (a 2 MiB multiple),
 * aligned to 2 MiB.  This is the allocation libcuda makes for every cuMemAlloc
 * (cards/memory/cuMemAlloc.md); the 2 MiB size is what lets small requests
 * share one.  libcuda asks PHYSICALITY=ALLOW_NONCONTIGUOUS with no attr2 and RM
 * writes back what it placed: contiguous 2 MiB pages (PAGE_SIZE=HUGE,
 * attr2=0x100005) when a run was free, noncontiguous huge pages otherwise
 * (probes/memory/mem_alloc_large, the capture's entry records).  A
 * stream-ordered pool's 32 MiB chunks are the same request with
 * COHERENCY_CACHED (`cached`), as libcuda makes them (mem_pool_reuse).
 */
NV_STATUS mc__rm_alloc_device_block(int ctl_fd, NvHandle root, NvHandle device, NvU64 size,
                                    bool cached, NvHandle *out_handle) {
    NV_MEMORY_ALLOCATION_PARAMS mp = {};
    NVOS64_PARAMETERS p = {};
    long r;

    mp.owner = root;
    mp.type = NVOS32_TYPE_IMAGE;
    mp.flags = NVOS32_ALLOC_FLAGS_IGNORE_BANK_PLACEMENT | NVOS32_ALLOC_FLAGS_MAP_NOT_REQUIRED |
               NVOS32_ALLOC_FLAGS_ALIGNMENT_FORCE | NVOS32_ALLOC_FLAGS_MEMORY_HANDLE_PROVIDED |
               NVOS32_ALLOC_FLAGS_PERSISTENT_VIDMEM;
    mp.attr = DRF_DEF(OS32, _ATTR, _LOCATION, _VIDMEM) |
              DRF_DEF(OS32, _ATTR, _PHYSICALITY, _ALLOW_NONCONTIGUOUS);
    if (cached) {
        mp.attr |= DRF_DEF(OS32, _ATTR, _COHERENCY, _CACHED);
    }

    mp.size = size;
    mp.alignment = 2ULL << 20; /* the huge page: a block starts on one */

    p.hRoot = root;
    p.hObjectParent = device;
    p.hObjectNew = mc__rm_new_handle();
    p.hClass = NV01_MEMORY_LOCAL_USER;
    p.pAllocParms = (NvP64)(uintptr_t)&mp;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_ALLOC, NVOS64_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_alloc_device_block failed: r=%ld status=0x%x", r, p.status);
        return mcl_ioctl_status(r, &p.status);
    }

    *out_handle = p.hObjectNew;
    return NV_OK;
}

/*
 * A host block at `va`, as libcuda allocates one for
 * cuMemHostAlloc(WRITECOMBINED) (probes/memory/mem_host_block in
 * libcuda-research), and cached for its free markers (mem_pool_track):
 * NV01_MEMORY_SYSTEM through RM_ALLOC, not GPU-cached;
 * CLIENT_GET_ADDR_SPACE_TYPE for the flags it will be mapped with;
 * RM_MAP_MEMORY with MAP_FIXED and RESERVE_ON_UNMAP, and the nvidiactl mmap
 * at `va`.  *out_rm_map is the key mc__rm_unmap_memory takes.
 */
NV_STATUS mc__rm_alloc_sysmem_block_at(int ctl_fd, NvHandle root, NvHandle device, NvU64 va,
                                       NvU64 size, bool write_combined, NvHandle *out_handle,
                                       NvP64 *out_rm_map) {
    NV_MEMORY_ALLOCATION_PARAMS mp = {};
    NV0000_CTRL_CLIENT_GET_ADDR_SPACE_TYPE_PARAMS space = {};
    NvU32 map_flags = DRF_DEF(OS33, _FLAGS, _MAP_FIXED, _ENABLE) |
                      DRF_DEF(OS33, _FLAGS, _RESERVE_ON_UNMAP, _ENABLE);
    NVOS64_PARAMETERS p = {};
    void *cpu;
    NV_STATUS st;
    long r;

    mp.owner = root;
    mp.type = NVOS32_TYPE_IMAGE;
    mp.flags = NVOS32_ALLOC_FLAGS_IGNORE_BANK_PLACEMENT | NVOS32_ALLOC_FLAGS_MAP_NOT_REQUIRED |
               NVOS32_ALLOC_FLAGS_MEMORY_HANDLE_PROVIDED;
    mp.attr = DRF_DEF(OS32, _ATTR, _PAGE_SIZE, _4KB) | DRF_DEF(OS32, _ATTR, _LOCATION, _PCI) |
              DRF_DEF(OS32, _ATTR, _PHYSICALITY, _NONCONTIGUOUS) |
              (write_combined ? DRF_DEF(OS32, _ATTR, _COHERENCY, _WRITE_COMBINE)
                              : DRF_DEF(OS32, _ATTR, _COHERENCY, _CACHED));
    mp.attr2 =
        DRF_DEF(OS32, _ATTR2, _ZBC, _PREFER_NO_ZBC) | DRF_DEF(OS32, _ATTR2, _GPU_CACHEABLE, _NO);
    mp.size = size;
    mp.alignment = 4096;

    p.hRoot = root;
    p.hObjectParent = device;
    p.hObjectNew = mc__rm_new_handle();
    p.hClass = NV01_MEMORY_SYSTEM;
    p.pAllocParms = (NvP64)(uintptr_t)&mp;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_ALLOC, NVOS64_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_alloc_sysmem_block failed: r=%ld status=0x%x", r, p.status);
        return mcl_ioctl_status(r, &p.status);
    }

    space.hObject = p.hObjectNew;
    space.mapFlags = map_flags;
    st = mc__rm_control(ctl_fd, root, root, NV0000_CTRL_CMD_CLIENT_GET_ADDR_SPACE_TYPE, &space,
                        sizeof(space));
    if (st == NV_OK) {
        st = mc__rm_map_memory_at_ex(ctl_fd, MC_CONTROL_DEV_PATH, root, device, p.hObjectNew, 0,
                                     size, map_flags, (void *)(uintptr_t)va, &cpu, out_rm_map);
    }

    if (st != NV_OK) {
        mc__rm_free_handle(ctl_fd, root, device, p.hObjectNew, "sysmem_block_rollback");
        return st;
    }

    *out_handle = p.hObjectNew;
    return NV_OK;
}

/* A clash with a handle someone else already holds in the client (an adopted
 * one) is retried with the next handle libmc picks; 16 tries bound the walk. */
#define ALLOC_MEMORY_TRIES 16

/* RM_ALLOC_MEMORY on `ioctl_fd`, a GPU fd registered with the client.  When
 * `pick`, a handle of ours is chosen, and the next one tried on a clash. */
static NV_STATUS alloc_memory_ioctl(int ioctl_fd, nv_ioctl_nvos02_parameters_with_fd *p,
                                    bool pick) {
    NV_STATUS st;

    for (int tries = 0;; tries++) {
        if (pick) {
            p->params.hObjectNew = mc__rm_new_handle();
        }

        long r = mcl_ioctl(
            ioctl_fd, MC_RM_IOWR(NV_ESC_RM_ALLOC_MEMORY, nv_ioctl_nvos02_parameters_with_fd), p);
        st = mcl_ioctl_status(r, &p->params.status);
        if (!pick || st != NV_ERR_INSERT_DUPLICATE_NAME || tries == ALLOC_MEMORY_TRIES - 1) {
            return st;
        }
    }
}

/*
 * NV_ESC_RM_ALLOC_MEMORY (escape 0x27): the NVOS02 path, for system memory
 * and OS descriptors.  The caller fills `params` except the status.
 *
 * Fd discipline (getting this wrong fails silently):
 *   - The ioctl goes to a REGISTER_FD'd device fd (escape is marked
 *     NV_ACTUAL_DEVICE_ONLY in escape.c).  That fd must be the selected
 *     card's `dev_path` so the REGISTER_FD binds this client to the same
 *     GPU the handle hierarchy names.
 *   - p.fd (the alloc fd) must be nvidiactl, because rm_create_mmap_
 *     context uses nv_get_ctl_state() to register the kernel mmap
 *     context.  We therefore open two fresh fds per allocation.
 *
 * Unlike NVOS64, RM does not choose a handle here: hObjectNew is passed by
 * value and keys the mmap context.  So a 0 hObjectNew is replaced by one
 * of ours, and on a clash with a handle someone else put in the client
 * (an adopted one) the next is tried.
 *
 * On NV_OK, *out_alloc_fd (if non-nullptr) receives the alloc fd: mmap it at
 * offset 0 to reach the memory, then close it.  Otherwise it is closed.
 */
NV_STATUS mc__rm_alloc_memory(int ctl_fd, const char *dev_path, NVOS02_PARAMETERS *params,
                              int *out_alloc_fd) {
    nv_ioctl_nvos02_parameters_with_fd p = {.params = *params};
    bool pick = params->hObjectNew == 0;
    int alloc_fd;
    int ioctl_fd;
    NV_STATUS st;

    alloc_fd = open(MC_CONTROL_DEV_PATH, O_RDWR | O_CLOEXEC);
    ioctl_fd = open(dev_path, O_RDWR | O_CLOEXEC);
    if (alloc_fd < 0 || ioctl_fd < 0) {
        MC_ERROR_LOG("mc__rm_alloc_memory: open fds: %s", strerror(errno));
        if (alloc_fd >= 0) {
            close(alloc_fd);
        }

        if (ioctl_fd >= 0) {
            close(ioctl_fd);
        }

        return NV_ERR_OPERATING_SYSTEM;
    }

    p.fd = alloc_fd;

    st = mc__rm_register_client_fd(ctl_fd, ioctl_fd);
    if (st == NV_OK) {
        st = alloc_memory_ioctl(ioctl_fd, &p, pick);
    }

    close(ioctl_fd);
    *params = p.params;
    if (st != NV_OK) {
        MC_ERROR_LOG("mc__rm_alloc_memory(class=0x%x) status=0x%x", params->hClass, st);
        close(alloc_fd);
        return st;
    }

    if (out_alloc_fd != nullptr) {
        *out_alloc_fd = alloc_fd;
    } else {
        close(alloc_fd);
    }

    return NV_OK;
}

/*
 * Allocate + pin host DRAM via NV01_MEMORY_SYSTEM (class 0x3e) using
 * NV_ESC_RM_ALLOC_MEMORY (escape 0x27) + nv_ioctl_nvos02_parameters_with_fd.
 * This helper both allocates the memory and mmaps it into userspace in a
 * single flow; *out_cpu_ptr receives the CPU VA.  Under UVM the same CPU
 * VA also becomes the GPU VA once the buffer goes through
 * UVM_MAP_EXTERNAL_ALLOCATION.
 *
 * Flag encoding (NVOS02_FLAGS bit positions from nvos.h):
 *   PHYSICALITY bits [7:4]   = NONCONTIGUOUS (1)
 *   COHERENCY   bits [15:12] = WRITE_COMBINE (2)
 *
 * The fds are mc__rm_alloc_memory's business.
 *
 * If `want_addr != nullptr`, mmap lands the VMA there with MAP_FIXED — this
 * is the libcuda pattern used to anchor the CPU alias inside the VA
 * pool (Paper F1 invariant: GPU VA == CPU VA).
 */
static NV_STATUS rm_alloc_sysmem_coh_at(int ctl_fd, const char *dev_path, NvHandle root,
                                        NvHandle device, NvU64 size, void *want_addr,
                                        NvU32 coherency, NvHandle *out_handle, void **out_cpu_ptr) {
    NVOS02_PARAMETERS p = {};
    int alloc_fd;
    void *addr;
    int mmap_flags;
    NV_STATUS st;

    p.hRoot = root;
    p.hObjectParent = device;
    p.hClass = NV01_MEMORY_SYSTEM;
    p.flags = DRF_DEF(OS02, _FLAGS, _PHYSICALITY, _NONCONTIGUOUS) |
              DRF_NUM(OS02, _FLAGS, _COHERENCY, coherency);
    p.limit = size - 1;

    st = mc__rm_alloc_memory(ctl_fd, dev_path, &p, &alloc_fd);
    if (st != NV_OK) {
        return st;
    }

    mmap_flags = MAP_SHARED;
    if (want_addr) {
        mmap_flags |= MAP_FIXED;
    }

    addr = mmap(want_addr, size, PROT_READ | PROT_WRITE, mmap_flags, alloc_fd, 0);
    if (addr == MAP_FAILED) {
        MC_ERROR_LOG("sysmem mmap failed: %s", strerror(errno));
        /* Roll back the RM allocation too — the object exists at this point,
         * and the caller only learns "failed" (handle 0), so nothing else can
         * free it.  Mirrors the ioctl-failure path above. */
        mc__rm_free_handle(ctl_fd, root, device, p.hObjectNew, "sysmem_mmap_rollback");
        close(alloc_fd);
        return NV_ERR_OPERATING_SYSTEM;
    }

    close(alloc_fd); /* the mapping holds its own reference to the file */
    if (out_cpu_ptr) {
        *out_cpu_ptr = addr;
    }

    *out_handle = p.hObjectNew;
    return NV_OK;
}

/*
 * Allocate host memory that the CPU will actually read.
 *
 * COHERENCY_CACHED leaves the userspace PTE at the kernel's default
 * write-back type, so loads hit the cache hierarchy normally.  This is the
 * right default for anything a user program touches: on H100 the same
 * buffer reads at ~11.8 GB/s cached versus ~32 MB/s write-combined — a
 * ~360x difference on the read side — and cached is also the faster of the
 * two for sequential stores, because full-cache-line writes to pinned
 * pages beat write-combining.
 *
 * Note the ABI's default is NOT this: NVOS02_FLAGS_COHERENCY_UNCACHED is
 * 0, so an allocation that simply omits the field gets UC-.  The value has
 * to be asked for explicitly.  (WRITE_BACK is accepted too, but RM folds
 * CACHED / WRITE_THROUGH / WRITE_PROTECT / WRITE_BACK onto one internal
 * NV_MEMORY_CACHED, so the two are indistinguishable past that point.)
 */
NV_STATUS mc__rm_alloc_sysmem_at(int ctl_fd, const char *dev_path, NvHandle root, NvHandle device,
                                 NvU64 size, void *want_addr, NvHandle *out_handle,
                                 void **out_cpu_ptr) {
    return rm_alloc_sysmem_coh_at(ctl_fd, dev_path, root, device, size, want_addr,
                                  NVOS02_FLAGS_COHERENCY_CACHED, out_handle, out_cpu_ptr);
}

/*
 * Write-combined variant, for memory the host writes and the GPU reads.
 *
 * Used for the control plane — pushbuffers, GPFIFO rings, USERD, release
 * semaphores, the compute QMD / CB0 / SASS images.  Those are produced by
 * the CPU in whole-buffer streaming stores and then consumed by the GPU;
 * WC suits that shape and keeps the pages out of the CPU's cache, so no
 * flush discipline is needed to make the GPU's view current.
 *
 * Do not reach for this for user data.  Anything the host reads back
 * belongs in mc__rm_alloc_sysmem_at.
 */
NV_STATUS mc__rm_alloc_sysmem_wc_at(int ctl_fd, const char *dev_path, NvHandle root,
                                    NvHandle device, NvU64 size, void *want_addr,
                                    NvHandle *out_handle, void **out_cpu_ptr) {
    return rm_alloc_sysmem_coh_at(ctl_fd, dev_path, root, device, size, want_addr,
                                  NVOS02_FLAGS_COHERENCY_WRITE_COMBINE, out_handle, out_cpu_ptr);
}

/*
 * Describe the host pages at [va, va + size) to RM as an OS descriptor
 * (NV01_MEMORY_SYSTEM_OS_DESCRIPTOR, cl0071.h): RM pins them and returns a
 * handle UVM can map.  libcuda does this for its pinned host blocks and for
 * cuMemHostRegister alike (probes/memory/mem_host, mem_host_block in
 * libcuda-research): on the context's GPU fd, with no alloc fd, since nothing
 * maps the memory through RM, and with the pages cached.  The call goes to the
 * card's node, not nvidiactl: ALLOC_MEMORY is device-only, and REGISTER_FD
 * bound the client to that card.
 */
static NV_STATUS alloc_os_descriptor(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                     NvU64 size, NvU32 flags, NvHandle *out_handle) {
    nv_ioctl_nvos02_parameters_with_fd p = {.fd = -1};
    NV_STATUS st;

    if (va == 0 || size == 0) {
        return NV_ERR_INVALID_ARGUMENT;
    }

    p.params.hRoot = root;
    p.params.hObjectParent = device;
    p.params.hClass = NV01_MEMORY_SYSTEM_OS_DESCRIPTOR;
    p.params.flags = flags;
    p.params.pMemory = (NvP64)va;
    p.params.limit = size - 1;

    st = alloc_memory_ioctl(dev_fd, &p, true);
    if (st != NV_OK) {
        MC_ERROR_LOG("mc__rm_alloc_os_descriptor failed: status=0x%x va=0x%" NvU64_fmtx
                     " size=0x%" NvU64_fmtx,
                     st, va, size);
        return st;
    }

    *out_handle = p.params.hObjectNew;
    return NV_OK;
}

NV_STATUS mc__rm_alloc_os_descriptor_at(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                        NvU64 size, NvHandle *out_handle) {
    return alloc_os_descriptor(dev_fd, root, device, va, size,
                               DRF_DEF(OS02, _FLAGS, _LOCATION, _PCI) |
                                   DRF_DEF(OS02, _FLAGS, _MAPPING, _NO_MAP) |
                                   DRF_DEF(OS02, _FLAGS, _PHYSICALITY, _NONCONTIGUOUS) |
                                   DRF_DEF(OS02, _FLAGS, _COHERENCY, _CACHED),
                               out_handle);
}

NV_STATUS mc__rm_alloc_os_descriptor_io_at(int dev_fd, NvHandle root, NvHandle device, NvU64 va,
                                           NvU64 size, NvHandle *out_handle) {
    /* libcuda's flags word for IOMEMORY: NO_MAP, every other field 0
     * (memory/mem_claims_host, cuMemHostRegister/iomemory). */
    static_assert(DRF_DEF(OS02, _FLAGS, _MAPPING, _NO_MAP) == 0x40000000u,
                  "libcuda's IOMEMORY descriptor flags");
    return alloc_os_descriptor(dev_fd, root, device, va, size,
                               DRF_DEF(OS02, _FLAGS, _MAPPING, _NO_MAP), out_handle);
}

/*
 * Allocate an NV50_MEMORY_VIRTUAL "carrier" inside the given VAS.
 *
 * This is the open-tree mapper-side handle for NV04_MAP_MEMORY_DMA.
 * VaSpaceApi itself has no resMapTo override (resMapTo_IMPL returns
 * NV_ERR_INVALID_OBJECT_HANDLE / 0x33), but VirtualMemory does
 * (virtmemMapTo_IMPL in virtual_mem.c).  So MAP_MEMORY_DMA's
 * `hDma` argument must be an NV50_MEMORY_VIRTUAL handle whose
 * `hVASpace` points at our actual VAS — a carrier-of-VAS.
 *
Each mapped resource gets its own carrier, sized to that resource: the
 * shape libcuda uses (`dmaOffset=0`, RM-chosen GPU VA).  One oversized carrier
 * shared by every mapping wedges the FB-resident control plane, so `size` is
 * the caller's resource size.
 */
NV_STATUS mc__rm_alloc_virtual_memory(int ctl_fd, NvHandle root, NvHandle device, NvHandle hvaspace,
                                      NvU64 size, NvHandle *out_handle, NvU64 *out_gpu_va_base) {
    NV_MEMORY_ALLOCATION_PARAMS mp = {};
    NVOS64_PARAMETERS p = {};
    long r;

    mp.owner = root;
    mp.type = NVOS32_TYPE_IMAGE;
    mp.flags = NVOS32_ALLOC_FLAGS_VIRTUAL | NVOS32_ALLOC_FLAGS_IGNORE_BANK_PLACEMENT |
               NVOS32_ALLOC_FLAGS_MEMORY_HANDLE_PROVIDED;
    mp.attr = DRF_DEF(OS32, _ATTR, _LOCATION, _PCI) |
              DRF_DEF(OS32, _ATTR, _PHYSICALITY, _NONCONTIGUOUS) |
              DRF_DEF(OS32, _ATTR, _PAGE_SIZE, _DEFAULT);
    mp.size = size;
    mp.alignment = 0x10000ULL; /* 64 KiB */
    mp.hVASpace = hvaspace;

    p.hRoot = root;
    p.hObjectParent = device;
    p.hObjectNew = mc__rm_new_handle();
    p.hClass = NV50_MEMORY_VIRTUAL;
    p.pAllocParms = (NvP64)(uintptr_t)&mp;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_ALLOC, NVOS64_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_alloc_virtual_memory failed: r=%ld status=0x%x", r, p.status);
        return mcl_ioctl_status(r, &p.status);
    }

    /* mp.offset is [IN/OUT] — RM writes back the chosen GPU VA base. */
    if (out_gpu_va_base) {
        *out_gpu_va_base = mp.offset;
    }

    *out_handle = p.hObjectNew;
    return NV_OK;
}

/*
 * Install a GPU MMU PTE that maps `hmemory` at a RM-chosen GPU VA
 * inside the VAS that backs `hvirt`.  Returns the GPU VA
 * (p.dmaOffset).  Used by the carrier VAS for everything: gpfifo+userd,
 * pushbuffer, semaphore, and crucially the BAR1 doorbell page (whose
 * hMemory is HOPPER_USERMODE_A — RM substitutes pBar1VF via the
 * usrmodeGetMemInterMapParams_IMPL override, so the resulting PTE
 * resolves GPU-VA → real BAR1).
 *
 * `hvirt` must be an NV50_MEMORY_VIRTUAL allocation (see
 * mc__rm_alloc_virtual_memory).  Passing a raw VAS handle here returns
 * 0x33 (INVALID_OBJECT_HANDLE) because VaSpaceApi has no resMapTo
 * override — the inter-map dispatch falls through to the default.
 *
 * flags = 0 lets RM allocate the VA itself; we have no Paper-F1
 * invariant to satisfy here (no UVM, no CPU alias for the GPU VA).
 */
NV_STATUS mc__rm_map_memory_dma(int ctl_fd, NvHandle client, NvHandle device, NvHandle hvirt,
                                NvHandle hmemory, NvU64 offset, NvU64 length, NvU64 want_gpu_va,
                                NvU64 *out_gpu_va) {
    NVOS46_PARAMETERS p = {};
    long r;

    p.hClient = client;
    p.hDevice = device; /* device handle, NOT subdevice */
    p.hDma = hvirt;     /* NV50_MEMORY_VIRTUAL carrier */
    p.hMemory = hmemory;
    p.offset = offset;
    p.length = length;
    /* When want_gpu_va != 0, set DMA_OFFSET_FIXED_TRUE and supply
     * `dmaOffset` as the requested GPU VA.  Forces RM to skip its
     * heap allocator (which empirically returns 0x1f INVALID_ARGUMENT
     * after the first map on this VAS) and just install the PTE at
     * the requested address inside the VirtualMemory carrier. */
    if (want_gpu_va != 0) {
        p.flags = DRF_DEF(OS46, _FLAGS, _DMA_OFFSET_FIXED, _TRUE);
        p.dmaOffset = want_gpu_va;
    } else {
        p.flags = 0;
    }

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_MAP_MEMORY_DMA, NVOS46_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_map_memory_dma(hMemory=0x%x) failed: r=%ld status=0x%x", hmemory, r,
                     p.status);
        return mcl_ioctl_status(r, &p.status);
    }

    *out_gpu_va = p.dmaOffset;
    return NV_OK;
}

/*
 * Counterpart to mc__rm_map_memory_dma — issues NV04_UNMAP_MEMORY_DMA
 * (escape 0x58 / NVOS47).  WARNs rather than ERRORs on failure: callers
 * are tearing down and carry on regardless.
 */
NV_STATUS mc__rm_unmap_memory_dma(int ctl_fd, NvHandle client, NvHandle device, NvHandle hvirt,
                                  NvHandle hmemory, NvU64 dma_offset) {
    NVOS47_PARAMETERS p = {};
    long r;

    p.hClient = client;
    p.hDevice = device;
    p.hDma = hvirt;
    p.hMemory = hmemory;
    p.flags = 0;
    p.dmaOffset = dma_offset;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_UNMAP_MEMORY_DMA, NVOS47_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_WARN_LOG("mc__rm_unmap_memory_dma(hMemory=0x%x) r=%ld status=0x%x", hmemory, r,
                    p.status);
    }

    return mcl_ioctl_status(r, &p.status);
}

/*
 * Map a memory object into userspace using NV_ESC_RM_MAP_MEMORY (escape
 * 0x4e).
 *
 * Verified pattern from real-CUDA strace:
 *   1. Open a fresh /dev/nvidia0 fd dedicated to this one mapping.
 *   2. mcl_ioctl(ctl_fd, esc=0x4e, {p.fd = fresh_fd, ...})
 *   3. mmap(pLinearAddress, length, prot, MAP_SHARED|MAP_FIXED, fresh_fd, 0)
 *      - offset is ALWAYS 0 (the physical mapping is encoded in the
 *        kernel mmap context attached to fresh_fd).
 *      - fresh_fd is "consumed" by nvidia_mmap and must not be reused.
 *
 * If `want_va != nullptr`, mmap lands the VMA there (libcuda pattern for
 * anchoring CPU aliases into the VA pool — Paper F1).
 */
NV_STATUS mc__rm_map_memory_at(int ctl_fd, const char *dev_path, NvHandle client, NvHandle device,
                               NvHandle hmem, NvU64 offset, NvU64 length, NvU32 flags,
                               void *want_addr, void **out_cpu) {
    return mc__rm_map_memory_at_ex(ctl_fd, dev_path, client, device, hmem, offset, length, flags,
                                   want_addr, out_cpu, nullptr);
}

/* mc__rm_map_memory_at that also returns RM's pLinearAddress, the key
 * mc__rm_unmap_memory needs.  It is RM's record of the mapping, not
 * necessarily the address the mmap landed at. */
NV_STATUS mc__rm_map_memory_at_ex(int ctl_fd, const char *dev_path, NvHandle client,
                                  NvHandle device, NvHandle hmem, NvU64 offset, NvU64 length,
                                  NvU32 flags, void *want_addr, void **out_cpu,
                                  NvP64 *out_rm_address) {
    nv_ioctl_nvos33_parameters_with_fd p = {};
    void *addr;
    int map_fd;
    int mmap_flags;
    long r;

    map_fd = open(dev_path, O_RDWR | O_CLOEXEC);
    if (map_fd < 0) {
        MC_ERROR_LOG("mc__rm_map_memory: open(%s): %s", dev_path, strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    p.params.hClient = client;
    p.params.hDevice = device;
    p.params.hMemory = hmem;
    p.params.offset = offset;
    p.params.length = length;
    p.params.flags = flags;
    p.fd = map_fd;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_MAP_MEMORY, nv_ioctl_nvos33_parameters_with_fd), &p);
    if (r != 0 || p.params.status != NV_OK) {
        MC_ERROR_LOG("mc__rm_map_memory: client=0x%x device=0x%x mem=0x%x len=%zu "
                     "status=0x%x",
                     client, device, hmem, (size_t)length, p.params.status);
        close(map_fd);
        return mcl_ioctl_status(r, &p.params.status);
    }

    mmap_flags = MAP_SHARED;
    if (want_addr) {
        mmap_flags |= MAP_FIXED;
    }

    addr = mmap(want_addr, length, PROT_READ | PROT_WRITE, mmap_flags, map_fd, 0);
    if (addr == MAP_FAILED) {
        MC_ERROR_LOG("mmap(MAP_FIXED, %p, len=%zu): %s", want_addr, (size_t)length,
                     strerror(errno));
        close(map_fd);
        /* RM already recorded the mapping, and the caller never gets its key. */
        mc__rm_unmap_memory(ctl_fd, client, device, hmem, p.params.pLinearAddress);
        return NV_ERR_OPERATING_SYSTEM;
    }

    close(map_fd); /* the mapping holds its own reference to the file */
    *out_cpu = addr;
    if (out_rm_address != nullptr) {
        *out_rm_address = p.params.pLinearAddress;
    }

    return NV_OK;
}

/* NV_ESC_RM_UNMAP_MEMORY (NVOS34) on the control fd (NV_CTL_DEVICE_ONLY in
 * escape.c): drop RM's record of a CPU mapping, keyed by the
 * pLinearAddress mc__rm_map_memory_ex returned.  The caller munmaps. */
NV_STATUS mc__rm_unmap_memory(int ctl_fd, NvHandle client, NvHandle device, NvHandle hmem,
                              NvP64 rm_address) {
    NVOS34_PARAMETERS p = {};
    long r;

    p.hClient = client;
    p.hDevice = device;
    p.hMemory = hmem;
    p.pLinearAddress = rm_address;

    r = mcl_ioctl(ctl_fd, MC_RM_IOWR(NV_ESC_RM_UNMAP_MEMORY, NVOS34_PARAMETERS), &p);
    if (r != 0 || p.status != NV_OK) {
        MC_WARN_LOG("mc__rm_unmap_memory(hMemory=0x%x) r=%ld status=0x%x", hmem, r, p.status);
    }

    return mcl_ioctl_status(r, &p.status);
}

/* Allocate a vidmem region and return both an hMemory + a host-visible
 * BAR1-aliased CPU mapping of it.  Used by the FB-carrier VAS to back
 * channel resources (PB / GPFIFO / USERD / sema) with FB pages while
 * still letting the host read/write via BAR1 for one-time setup
 * pushbuffer writes and failure-path diagnostics.
 *
 * Backing path:
 *   - mc__rm_alloc_vidmem allocates the FB region (NV01_MEMORY_LOCAL_USER).
 *   - mc__rm_map_memory_at with NVOS33_FLAGS_MAPPING_REFLECTED produces a
 *     BAR1 alias the kernel kbus layer routes through pBar1VF.
 *
 * The host-visible CPU pointer's load/store traffic on the hot path is
 * minimal: PBDMA reads PB/GPFIFO/USERD through the GPU MMU PTE, not
 * BAR1, and the SM-author kernel writes them through the same path.
 * BAR1 is only used at bring-up (host-built SET_OBJECT pushbuffer) and
 * for diagnostics.
 *
 * If `want_va` is non-nullptr, MAP_FIXED anchors the BAR1 mmap at that
 * address (Paper-F1 VA pool placement).  Stores the new vidmem hMemory in
 * *out_handle and the BAR1 CPU VA in *out_cpu_va.  On failure the vidmem
 * allocation is rolled back. */
NV_STATUS mc__rm_alloc_vidmem_bar1_at(int ctl_fd, const char *dev_path, NvHandle client,
                                      NvHandle device, NvU64 size, NvU64 alignment, void *want_va,
                                      NvHandle *out_handle, void **out_cpu_va) {
    NvHandle h_mem;
    void *cpu;
    NV_STATUS st;

    st = mc__rm_alloc_vidmem(ctl_fd, client, device, size, alignment, &h_mem, nullptr);
    if (st != NV_OK) {
        return st;
    }

    st = mc__rm_map_memory_at(ctl_fd, dev_path, client, device, h_mem,
                              /*offset=*/0, size,
                              DRF_NUM(OS33, _FLAGS, _MAPPING, NVOS33_FLAGS_MAPPING_REFLECTED),
                              want_va, &cpu);
    if (st != NV_OK) {
        /* Roll back: the vidmem alloc lives independently of the mapping
         * so we can free it directly without an unmap step. */
        mc__rm_free_handle(ctl_fd, client, device, h_mem, "rm_alloc_vidmem_bar1_at_rollback");
        return st;
    }

    *out_handle = h_mem;
    *out_cpu_va = cpu;
    return NV_OK;
}

/* Convenience wrapper: mc__rm_map_memory without pre-reserved want_va — RM's
 * pLinearAddress is used as the mmap target.  Used for the two
 * HOPPER_USERMODE_A register windows, which are the only mappings that
 * do not need the Paper-F1 identity VA (no GPU-side alias of them
 * exists); every buffer with a GPU alias goes through mc__rm_map_memory_at. */
NV_STATUS mc__rm_map_memory(int ctl_fd, const char *dev_path, NvHandle client, NvHandle device,
                            NvHandle hmem, NvU64 offset, NvU64 length, NvU32 flags,
                            void **out_cpu) {
    return mc__rm_map_memory_at(ctl_fd, dev_path, client, device, hmem, offset, length, flags,
                                nullptr, out_cpu);
}

/*
 * Register the whole of an allocation (hMemory, size bytes) at its GPU VA with
 * the P2P object.  Registration is the one step libcuda takes per device block
 * that the GPU VA mapping does not need, so it is separate from the mapping.
 */
NV_STATUS mc__rm_register_vidmem(int ctl_fd, NvHandle root, NvHandle p2p, NvHandle h_mem,
                                 NvU64 gpu_va, NvU64 size) {
    NV503C_CTRL_REGISTER_VIDMEM_PARAMS params = {
        .hMemory = h_mem,
        .address = gpu_va,
        .size = size,
        .offset = 0,
    };
    return mc__rm_control(ctl_fd, root, p2p, NV503C_CTRL_CMD_REGISTER_VIDMEM, &params,
                          sizeof(params));
}

/* Undo mc__rm_register_vidmem for hMemory, before the memory is freed. */
NV_STATUS mc__rm_unregister_vidmem(int ctl_fd, NvHandle root, NvHandle p2p, NvHandle h_mem) {
    NV503C_CTRL_UNREGISTER_VIDMEM_PARAMS params = {.hMemory = h_mem};
    return mc__rm_control(ctl_fd, root, p2p, NV503C_CTRL_CMD_UNREGISTER_VIDMEM, &params,
                          sizeof(params));
}
