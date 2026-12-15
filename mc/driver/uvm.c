/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/uvm.c — UVM ioctl wrappers (UVM_INITIALIZE, UVM_REGISTER_GPU,
 * UVM_REGISTER_GPU_VASPACE, UVM_REGISTER_CHANNEL, UVM_MAP_EXTERNAL_*,
 * UVM_UNREGISTER_*, UVM_FREE).
 *
 * UVM ioctls differ from RM ioctls in two ways:
 *   - Raw integer command numbers (the UVM dispatcher in
 *     kernel-open/nvidia-uvm/uvm.c switches on cmd directly; there is
 *     no _IO{R,W,WR} size/type encoding).  Pass the integer from
 *     uvm_ioctl.h directly as cmd.
 *   - Status is in params.rmStatus (NV_STATUS at the end of every UVM
 *     param struct), not in the syscall return.  ioctl() returns 0 on
 *     syscall success regardless of UVM-level errors — always check
 *     rmStatus.
 */

#define _GNU_SOURCE
#include "driver/uvm.h"

#include "base/log.h"
#include "driver/rm.h"

#include <nvtypes.h>

#include <nvCpuUuid.h>
#include <nv_uvm_user_types.h>
#include <nvos.h>
#include <uvm_ioctl.h>
#include <uvm_linux_ioctl.h>
#include <uvm_types.h>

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

#define MCL_ENABLE_UNSTABLE_API 1
#include <mc/mcl.h> /* mcl_ioctl: every ioctl goes through the hook */

/*
 * UVM_INITIALIZE — must be the first ioctl on the primary /dev/nvidia-uvm
 * fd.  Its command number 0x30000001 is special (outside the small
 * UVM_IOCTL_BASE range) because it's the one-time initialization step
 * that precedes the regular dispatcher.
 */
static NV_STATUS uvm_initialize(int uvm_fd) {
    UVM_INITIALIZE_PARAMS p = {};
    long r = mcl_ioctl(uvm_fd, UVM_INITIALIZE, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_ERROR_LOG("UVM_INITIALIZE r=%ld rmStatus=0x%x", r, p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * UVM_MM_INITIALIZE — issued on a SECONDARY /dev/nvidia-uvm fd.  Its
 * only job is to have the kernel hold a reference on the calling
 * process's mm_struct via the file descriptor, so on process exit the
 * kernel calls uvm_mm_release() (triggered by fd close) BEFORE
 * uvm_release() runs — giving UVM a chance to drain outstanding faults
 * while the mm is still valid.
 *
 * Without it, uvm_va_space_mm_or_current_retain() inside
 * UVM_REGISTER_GPU_VASPACE returns nullptr, causing that ioctl to fail
 * with NV_ERR_PAGE_TABLE_NOT_AVAIL (0x5d).
 *
 * Some platforms don't need it and reply NV_WARN_NOTHING_TO_DO (0x10006)
 * — on those we close the secondary fd immediately and report fd -1.
 * Everywhere else it is handed back to the caller, which must keep it
 * open while the VA space is in use and close it at teardown: it holds a
 * reference on the primary fd's file (uvm_release_mm fputs it), so as
 * long as it is open the whole VA space outlives close(uvm_fd).
 */
static NV_STATUS uvm_mm_initialize(int uvm_fd, int *out_mm_fd) {
    UVM_MM_INITIALIZE_PARAMS p = {};
    int uvm_fd_mm;
    long r;

    uvm_fd_mm = open("/dev/nvidia-uvm", O_RDWR | O_CLOEXEC);
    if (uvm_fd_mm < 0) {
        MC_ERROR_LOG("open(/dev/nvidia-uvm) for MM: %s", strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    *out_mm_fd = -1;
    p.uvmFd = uvm_fd;
    r = mcl_ioctl(uvm_fd_mm, UVM_MM_INITIALIZE, &p);
    if (r != 0) {
        MC_ERROR_LOG("UVM_MM_INITIALIZE syscall: %s", strerror(errno));
        close(uvm_fd_mm);
        return NV_ERR_OPERATING_SYSTEM;
    }

    if (p.rmStatus == NV_OK) {
        *out_mm_fd = uvm_fd_mm;
        return NV_OK;
    }

    if (p.rmStatus == NV_WARN_NOTHING_TO_DO) {
        close(uvm_fd_mm);
        return NV_OK;
    }

    MC_ERROR_LOG("UVM_MM_INITIALIZE rmStatus=0x%x", p.rmStatus);
    close(uvm_fd_mm);
    return p.rmStatus;
}

/* Open /dev/nvidia-uvm and initialize it for this process: UVM_INITIALIZE,
 * then UVM_MM_INITIALIZE.  *out_mm_fd is -1 where the platform needs none;
 * otherwise close it before the primary fd (see uvm_mm_initialize). */
NV_STATUS mc__uvm_open(int *out_uvm_fd, int *out_mm_fd) {
    int uvm_fd;
    int mm_fd = -1;
    NV_STATUS st;

    uvm_fd = open("/dev/nvidia-uvm", O_RDWR | O_CLOEXEC);
    if (uvm_fd < 0) {
        MC_ERROR_LOG("open(/dev/nvidia-uvm): %s", strerror(errno));
        return NV_ERR_OPERATING_SYSTEM;
    }

    st = uvm_initialize(uvm_fd);
    if (st == NV_OK) {
        st = uvm_mm_initialize(uvm_fd, &mm_fd);
    }

    if (st != NV_OK) {
        close(uvm_fd);
        return st;
    }

    *out_uvm_fd = uvm_fd;
    *out_mm_fd = mm_fd;
    return NV_OK;
}

/* UVM_PAGEABLE_MEM_ACCESS: whether the GPUs this process registers can access
 * its pageable memory (HMM or ATS).  libcuda asks right after
 * UVM_INITIALIZE and sizes its device-block windows by the answer (block.c). */
NV_STATUS mc__uvm_pageable_mem_access(int uvm_fd, bool *out_pageable) {
    UVM_PAGEABLE_MEM_ACCESS_PARAMS p = {};
    long r = mcl_ioctl(uvm_fd, UVM_PAGEABLE_MEM_ACCESS, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_ERROR_LOG("UVM_PAGEABLE_MEM_ACCESS r=%ld rmStatus=0x%x", r, p.rmStatus);
    } else {
        *out_pageable = p.pageableMemAccess;
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * UVM_REGISTER_GPU_VASPACE — hands our RM-allocated h_vaspace (with the
 * IS_EXTERNALLY_OWNED flag) to UVM so UVM can install GPU-MMU PTEs into
 * its page tables.  Must run after UVM_REGISTER_GPU.
 */
NV_STATUS mc__uvm_register_gpu_vaspace(int uvm_fd, int dev_fd, NvHandle h_client,
                                       const NvU8 inst_uuid[NV_UUID_LEN], NvHandle h_vaspace) {
    UVM_REGISTER_GPU_VASPACE_PARAMS p = {};
    long r;
    memcpy(p.gpuUuid.uuid, inst_uuid, NV_UUID_LEN);
    p.rmCtrlFd = dev_fd;
    p.hClient = h_client;
    p.hVaSpace = h_vaspace;

    r = mcl_ioctl(uvm_fd, UVM_REGISTER_GPU_VASPACE, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_ERROR_LOG("UVM_REGISTER_GPU_VASPACE rmStatus=0x%x", p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * Declare an already-reserved CPU VA range as UVM-external — UVM claims
 * authority over page-table entries for that range.  The companion
 * mc__uvm_map_external_allocation_at() then installs actual PTEs.
 */
NV_STATUS mc__uvm_create_external_range_at(int uvm_fd, NvU64 base, NvU64 size, const char *label) {
    UVM_CREATE_EXTERNAL_RANGE_PARAMS p = {};
    long r;
    p.base = base;
    p.length = size;
    r = mcl_ioctl(uvm_fd, UVM_CREATE_EXTERNAL_RANGE, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_ERROR_LOG("CREATE_EXTERNAL_RANGE(%s) rmStatus=0x%x", label, p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * Install GPU MMU PTEs at [base, base+size) pointing to hMemory.
 *
 * UVM_MAP_EXTERNAL_ALLOCATION_PARAMS embeds a 256-slot perGpuAttributes
 * array (UVM_MAX_GPUS) — ~9 KiB total.  We heap-allocate via calloc to
 * keep stack usage bounded.  gpuAttributesCount = 1 means "configure
 * only slot [0]"; the remaining 255 slots are ignored.  Our only GPU
 * goes in slot 0 with Default caching/format/compression.
 */
NV_STATUS mc__uvm_map_external_allocation_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                             const NvU8 inst_uuid[NV_UUID_LEN], NvHandle hMemory,
                                             NvU64 base, NvU64 size, NvU64 offset,
                                             const char *label) {
    UVM_MAP_EXTERNAL_ALLOCATION_PARAMS *p;
    UvmGpuMappingAttributes *attr;
    NV_STATUS st;
    long r;

    p = calloc(1, sizeof(*p));
    if (p == nullptr) {
        MC_ERROR_LOG("calloc MAP_EXTERNAL");
        return NV_ERR_NO_MEMORY;
    }

    p->base = base;
    p->length = size;
    p->offset = offset;
    p->gpuAttributesCount = 1;
    p->rmCtrlFd = dev_fd;
    p->hClient = h_client;
    p->hMemory = hMemory;

    attr = &p->perGpuAttributes[0];
    memcpy(attr->gpuUuid.uuid, inst_uuid, NV_UUID_LEN);
    attr->gpuMappingType = UvmGpuMappingTypeReadWriteAtomic;
    attr->gpuCachingType = UvmGpuCachingTypeDefault;
    attr->gpuFormatType = UvmGpuFormatTypeDefault;
    attr->gpuElementBits = UvmGpuFormatElementBitsDefault;
    attr->gpuCompressionType = UvmGpuCompressionTypeDefault;

    r = mcl_ioctl(uvm_fd, UVM_MAP_EXTERNAL_ALLOCATION, p);
    st = p->rmStatus;
    free(p);
    if (r != 0 || st != NV_OK) {
        MC_ERROR_LOG("MAP_EXTERNAL_ALLOCATION(%s) r=%ld rmStatus=0x%x", label, r, st);
    }

    return mcl_ioctl_status(r, &st);
}

/*
 * Map `size` bytes of hMemory, starting `offset` bytes in, at GPU VA `base`:
 * UVM_CREATE_EXTERNAL_RANGE declares [base, base+size) UVM-owned, then
 * UVM_MAP_EXTERNAL_ALLOCATION installs the PTEs.  The range is freed again if
 * the map fails.
 *
 * Which VA to use is the caller's decision.  libmc's rule (GPU VA == CPU VA
 * for anything with a CPU alias, a PROT_NONE placeholder otherwise) lives in
 * gpu/vaspace.c.
 */
NV_STATUS mc__uvm_map_buffer_range_at(int uvm_fd, int dev_fd, NvHandle h_client,
                                      const NvU8 inst_uuid[NV_UUID_LEN], NvHandle hMemory,
                                      NvU64 base, NvU64 size, NvU64 offset, const char *label) {
    NV_STATUS st = mc__uvm_create_external_range_at(uvm_fd, base, size, label);
    if (st != NV_OK) {
        return st;
    }

    st = mc__uvm_map_external_allocation_at(uvm_fd, dev_fd, h_client, inst_uuid, hMemory, base,
                                            size, offset, label);
    if (st != NV_OK) {
        mc__uvm_free_range(uvm_fd, base, label);
    }

    return st;
}

/*
 * UVM_REGISTER_CHANNEL — mandatory before NVA06F_CTRL_CMD_GPFIFO_SCHEDULE
 * on externally-owned VA spaces (see "Bug 1737765" in
 * kernel-open/nvidia-uvm/uvm_user_channel.c).
 *
 * base/length reserve a VA window in UVM that user mappings must not
 * overlap; the caller chooses it.
 */
NV_STATUS mc__uvm_register_channel(int uvm_fd, int dev_fd, NvHandle h_client,
                                   const NvU8 inst_uuid[NV_UUID_LEN], NvHandle h_channel,
                                   NvU64 base, NvU64 length) {
    UVM_REGISTER_CHANNEL_PARAMS p = {};
    long r;
    memcpy(p.gpuUuid.uuid, inst_uuid, NV_UUID_LEN);
    p.rmCtrlFd = dev_fd;
    p.hClient = h_client;
    p.hChannel = h_channel;
    p.base = base;
    p.length = length;

    r = mcl_ioctl(uvm_fd, UVM_REGISTER_CHANNEL, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_ERROR_LOG("UVM_REGISTER_CHANNEL rmStatus=0x%x", p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * UVM_UNREGISTER_CHANNEL (cmd 28).  Counterpart to mc__uvm_register_channel.
 * Must run BEFORE the RM-side channel free; otherwise UVM still holds a
 * dup of the channel object and the free races.
 */
NV_STATUS mc__uvm_unregister_channel(int uvm_fd, NvHandle h_client, NvHandle h_channel) {
    UVM_UNREGISTER_CHANNEL_PARAMS p = {};
    long r;
    p.hClient = h_client;
    p.hChannel = h_channel;
    r = mcl_ioctl(uvm_fd, UVM_UNREGISTER_CHANNEL, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_WARN_LOG("UVM_UNREGISTER_CHANNEL rmStatus=0x%x", p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * UVM_UNMAP_EXTERNAL (cmd 66).  Counterpart to the UVM_MAP_EXTERNAL_
 * ALLOCATION side of mc__uvm_map_buffer_range_at.  There is no explicit
 * counterpart to UVM_CREATE_EXTERNAL_RANGE — the range is reaped when
 * the VA space is unregistered.  Unmapping each buffer explicitly gives
 * UVM an unambiguous point to flush GPU MMU PTEs for that range.
 */
NV_STATUS mc__uvm_unmap_buffer(int uvm_fd, const NvU8 inst_uuid[NV_UUID_LEN], NvU64 base,
                               NvU64 length, const char *label) {
    UVM_UNMAP_EXTERNAL_PARAMS p = {};
    long r;
    p.base = base;
    p.length = length;
    memcpy(p.gpuUuid.uuid, inst_uuid, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_UNMAP_EXTERNAL, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_WARN_LOG("UVM_UNMAP_EXTERNAL(%s) rmStatus=0x%x", label, p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * UVM_FREE (cmd 34).  cudaHostUnregister uses this for each
 * CREATE_EXTERNAL_RANGE segment it made for a registered host pointer.
 * Unlike UVM_UNMAP_EXTERNAL it takes only the range base.
 */
NV_STATUS mc__uvm_free_range(int uvm_fd, NvU64 base, const char *label) {
    UVM_FREE_PARAMS p = {};
    long r;
    p.base = base;
    r = mcl_ioctl(uvm_fd, UVM_FREE, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_WARN_LOG("UVM_FREE(%s base=0x%llx) rmStatus=0x%x", label, (unsigned long long)base,
                    p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/* A managed range's calls, as libcuda makes them for cuMemAllocManaged and
 * cuMemFree (probes/memory/mem_managed_block in libcuda-research):
 * [base, base + length) must be mapped from the UVM fd. */
NV_STATUS mc__uvm_validate_va_range(int uvm_fd, NvU64 base, NvU64 length) {
    UVM_VALIDATE_VA_RANGE_PARAMS p = {.base = base, .length = length};
    long r = mcl_ioctl(uvm_fd, UVM_VALIDATE_VA_RANGE, &p);

    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_disable_read_duplication(int uvm_fd, NvU64 base, NvU64 length) {
    UVM_DISABLE_READ_DUPLICATION_PARAMS p = {.requestedBase = base, .length = length};
    long r = mcl_ioctl(uvm_fd, UVM_DISABLE_READ_DUPLICATION, &p);

    return mcl_ioctl_status(r, &p.rmStatus);
}

/* UVM_ALLOC_SEMAPHORE_POOL over [base, base + length), already mapped from the
 * UVM fd: read-write-atomic and uncached on the one GPU, as libcuda asks. */
NV_STATUS mc__uvm_alloc_semaphore_pool(int uvm_fd, NvU64 base, NvU64 length,
                                       const NvU8 inst_uuid[NV_UUID_LEN]) {
    UVM_ALLOC_SEMAPHORE_POOL_PARAMS *p = calloc(1, sizeof(*p));
    UvmGpuMappingAttributes *attr;
    NV_STATUS st;
    long r;

    if (p == nullptr) {
        return NV_ERR_NO_MEMORY;
    }

    p->base = base;
    p->length = length;
    p->gpuAttributesCount = 1;
    attr = &p->perGpuAttributes[0];
    memcpy(attr->gpuUuid.uuid, inst_uuid, NV_UUID_LEN);
    attr->gpuMappingType = UvmGpuMappingTypeReadWriteAtomic;
    attr->gpuCachingType = UvmGpuCachingTypeForceUncached;
    attr->gpuFormatType = UvmGpuFormatTypeDefault;
    attr->gpuElementBits = UvmGpuFormatElementBitsDefault;
    attr->gpuCompressionType = UvmGpuCompressionTypeDefault;
    r = mcl_ioctl(uvm_fd, UVM_ALLOC_SEMAPHORE_POOL, p);
    st = mcl_ioctl_status(r, &p->rmStatus);
    free(p);
    return st;
}

NV_STATUS mc__uvm_migrate(int uvm_fd, NvU64 base, NvU64 length, const NvU8 uuid[NV_UUID_LEN],
                          NvS32 cpu_numa_node, NvU64 semaphore, NvU32 payload) {
    UVM_MIGRATE_PARAMS p = {.base = base,
                            .length = length,
                            .flags = semaphore != 0 ? UVM_MIGRATE_FLAG_ASYNC : 0,
                            .semaphoreAddress = semaphore,
                            .semaphorePayload = payload,
                            .cpuNumaNode = cpu_numa_node};
    long r;

    memcpy(p.destinationUuid.uuid, uuid, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_MIGRATE, &p);
    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_discard(int uvm_fd, NvU64 base, NvU64 length, NvU64 flags) {
    UVM_DISCARD_PARAMS p = {.base = base, .length = length, .flags = flags};
    long r = mcl_ioctl(uvm_fd, UVM_DISCARD, &p);

    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_enable_read_duplication(int uvm_fd, NvU64 base, NvU64 length) {
    UVM_ENABLE_READ_DUPLICATION_PARAMS p = {.requestedBase = base, .length = length};
    long r = mcl_ioctl(uvm_fd, UVM_ENABLE_READ_DUPLICATION, &p);

    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_set_accessed_by(int uvm_fd, NvU64 base, NvU64 length,
                                  const NvU8 uuid[NV_UUID_LEN]) {
    UVM_SET_ACCESSED_BY_PARAMS p = {.requestedBase = base, .length = length};
    long r;

    memcpy(p.accessedByUuid.uuid, uuid, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_SET_ACCESSED_BY, &p);
    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_set_preferred_location(int uvm_fd, NvU64 base, NvU64 length,
                                         const NvU8 uuid[NV_UUID_LEN], NvS32 cpu_numa_node) {
    UVM_SET_PREFERRED_LOCATION_PARAMS p = {
        .requestedBase = base, .length = length, .preferredCpuNumaNode = cpu_numa_node};
    long r;

    memcpy(p.preferredLocation.uuid, uuid, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_SET_PREFERRED_LOCATION, &p);
    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_unset_accessed_by(int uvm_fd, NvU64 base, NvU64 length,
                                    const NvU8 uuid[NV_UUID_LEN]) {
    UVM_UNSET_ACCESSED_BY_PARAMS p = {.requestedBase = base, .length = length};
    long r;

    memcpy(p.accessedByUuid.uuid, uuid, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_UNSET_ACCESSED_BY, &p);
    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_unset_preferred_location(int uvm_fd, NvU64 base, NvU64 length) {
    UVM_UNSET_PREFERRED_LOCATION_PARAMS p = {.requestedBase = base, .length = length};
    long r = mcl_ioctl(uvm_fd, UVM_UNSET_PREFERRED_LOCATION, &p);

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * UVM_UNREGISTER_GPU_VASPACE (cmd 26).  Counterpart to
 * UVM_REGISTER_GPU_VASPACE.  Detaches our externally-owned
 * FERMI_VASPACE_A from UVM, flushing any remaining GPU MMU PTEs UVM
 * had cached for this address space.
 */
NV_STATUS mc__uvm_unregister_gpu_vaspace(int uvm_fd, const NvU8 inst_uuid[NV_UUID_LEN]) {
    UVM_UNREGISTER_GPU_VASPACE_PARAMS p = {};
    long r;
    memcpy(p.gpuUuid.uuid, inst_uuid, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_UNREGISTER_GPU_VASPACE, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_WARN_LOG("UVM_UNREGISTER_GPU_VASPACE rmStatus=0x%x", p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_enable_peer_access(int uvm_fd, const NvU8 a[NV_UUID_LEN],
                                     const NvU8 b[NV_UUID_LEN]) {
    UVM_ENABLE_PEER_ACCESS_PARAMS p = {};
    long r;

    memcpy(p.gpuUuidA.uuid, a, NV_UUID_LEN);
    memcpy(p.gpuUuidB.uuid, b, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_ENABLE_PEER_ACCESS, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_ERROR_LOG("UVM_ENABLE_PEER_ACCESS rmStatus=0x%x", p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

NV_STATUS mc__uvm_disable_peer_access(int uvm_fd, const NvU8 a[NV_UUID_LEN],
                                      const NvU8 b[NV_UUID_LEN]) {
    UVM_DISABLE_PEER_ACCESS_PARAMS p = {};
    long r;

    memcpy(p.gpuUuidA.uuid, a, NV_UUID_LEN);
    memcpy(p.gpuUuidB.uuid, b, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_DISABLE_PEER_ACCESS, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_WARN_LOG("UVM_DISABLE_PEER_ACCESS rmStatus=0x%x", p.rmStatus);
    }

    return mcl_ioctl_status(r, &p.rmStatus);
}

/*
 * UVM_REGISTER_GPU for a GPU named by its UUID alone: no RM client or control
 * fd (rmCtrlFd -1, hClient 0), which is how libcuda's cuInit registers the
 * visible GPUs (cards/init/cuInit.md).  `inst_uuid` is what UVM writes back.
 */
NV_STATUS mc__uvm_register_gpu_uuid(int uvm_fd, const NvU8 phys_uuid[NV_UUID_LEN],
                                    NvU8 out_inst_uuid[NV_UUID_LEN]) {
    UVM_REGISTER_GPU_PARAMS p = {};
    long r;

    memcpy(p.gpu_uuid.uuid, phys_uuid, NV_UUID_LEN);
    p.rmCtrlFd = -1;
    p.hClient = 0;
    p.hSmcPartRef = 0;

    r = mcl_ioctl(uvm_fd, UVM_REGISTER_GPU, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_ERROR_LOG("UVM_REGISTER_GPU (uuid) rmStatus=0x%x", p.rmStatus);
        return mcl_ioctl_status(r, &p.rmStatus);
    }

    memcpy(out_inst_uuid, p.gpu_uuid.uuid, NV_UUID_LEN);
    return NV_OK;
}

/* UVM_PAGEABLE_MEM_ACCESS_ON_GPU: whether `uuid` can reach pageable memory,
 * asked once per registered GPU (libcuda, after UVM_REGISTER_GPU). */
NV_STATUS mc__uvm_pageable_mem_access_on_gpu(int uvm_fd, const NvU8 uuid[NV_UUID_LEN],
                                             bool *out_pageable) {
    UVM_PAGEABLE_MEM_ACCESS_ON_GPU_PARAMS p = {};
    long r;

    memcpy(p.gpu_uuid.uuid, uuid, NV_UUID_LEN);
    r = mcl_ioctl(uvm_fd, UVM_PAGEABLE_MEM_ACCESS_ON_GPU, &p);
    if (r != 0 || p.rmStatus != NV_OK) {
        MC_ERROR_LOG("UVM_PAGEABLE_MEM_ACCESS_ON_GPU rmStatus=0x%x", p.rmStatus);
        return mcl_ioctl_status(r, &p.rmStatus);
    }

    *out_pageable = p.pageableMemAccess;
    return NV_OK;
}
