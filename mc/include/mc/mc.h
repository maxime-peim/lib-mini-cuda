/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc.h — the stable libmc API: a CUDA-driver-like library over raw NVIDIA
 * driver ioctls, with no CUDA runtime and no libcuda involved.  This header
 * only includes the topic headers: types and statuses (mc_types.h), process,
 * devices and contexts (mc_device.h), allocation and copies (mc_mem.h),
 * stream-ordered pools (mc_mempool.h), pointer attributes (mc_pointer.h),
 * managed-memory hints (mc_uvm.h), streams and events (mc_stream.h), and
 * modules and launches (mc_kernel.h).
 *
 * Invariants the library enforces for you:
 *   - Paper F1: for a host allocation (mc_malloc_host,
 *     mc_malloc_host_wc, mc_malloc_managed, and a mc_host_register range) the
 *     pointer is BOTH the CPU VA and the GPU VA.  Pass the same pointer to the
 *     host side and as source or destination to mc_memcpy.
 *   - mc_memcpy is synchronous: it returns only after the copy has finished,
 *     however long that takes, or MC_EILLEGAL_ADDRESS or MC_ELAUNCH_FAILED
 *     once the GPU has torn the channel down after an error such as an MMU
 *     fault.  mc_memcpy_async queues the copy on a stream and returns at
 *     once; see "Streams and events" below.
 *
 * Threads.  A context takes one call at a time: callers must not call into one
 * context from two threads at once.  Different contexts may be driven from
 * different threads concurrently, as with libcuda.  Each context runs two internal workers,
 * each started on first use.  One runs mc_mem_prefetch, started by the first prefetch that
 * has to queue; it touches only UVM and the prefetch semaphore pool.  The other runs host
 * functions and stream callbacks, started by the first launch, for its own context (see
 * mc_stream.h).  mc_driver_init and the device
 * queries (mc_device_get_*) hold a process-wide lock and may be called from any
 * thread.
 *
 * Citations.  Measured behaviour comes from the libcuda-research repository
 * (https://github.com/maxime-peim/libcuda-research).  Probes are named by their
 * path there, for example memory/mem_pointer.  Driver release numbers are given
 * where a figure was measured.
 *
 * Pointers returned by mc_malloc_device are NOT CPU-dereferenceable.  Reading
 * or writing them from CPU code is undefined behaviour; treat them as opaque
 * device handles and move data in/out via mc_memcpy.
 */
#ifndef MC_H
#define MC_H

#include <mc/mc_device.h>
#include <mc/mc_kernel.h>
#include <mc/mc_mem.h>
#include <mc/mc_mempool.h>
#include <mc/mc_pointer.h>
#include <mc/mc_stream.h>
#include <mc/mc_types.h>
#include <mc/mc_uvm.h>

#endif /* MC_H */
