# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# libmc's device kernels.  The stable one, .cu -> .cubin ->
# mc/arch/<arch>/<name>_cubin.h (tools/gen_kernel_cubin.sh), loaded whole by
# the module loader:
#
#   copy         mc/stream/kernels/copy.cu: device-to-device copies, which
#                libcuda runs as a compute launch on the graphics channel.
#
# The research paths', .cu -> .cubin -> .text bytes ->
# mc/experimental/arch/<arch>/<kernel>_sass.h:
#
#   sm_owner     a single SM thread authors an entire CE-channel submission --
#                pushbuffer methods, GPFIFO entry, USERD GPPut, BAR1 doorbell.
#   store_dword  one thread, one system-scope store.  The minimal demonstration
#                that an SM store can ring a doorbell and wake PBDMA.
#
# The generated headers are committed, so a checkout builds without nvcc; the
# kernels target (not part of the default build) regenerates them through
# tools/gen_kernel_sass.sh.  Reviewers see the SASS bytes diff in git, which is
# the only honest review surface for hand-managed machine code.
#
# The assertions are the load-bearing part.  What matters about these kernels
# is the SCOPE and ORDERING of their stores, and that is a property of nvcc's
# lowering rather than anything the source can guarantee.  A toolkit that
# weakened STG.E.STRONG.SYS to a plain store, or coalesced the pushbuffer
# writes, would produce a kernel that still compiles and looks right but lets
# PBDMA observe the pushbuffer, GPFIFO entry and USERD update out of order.
#
# The mnemonics were established by running `cuobjdump --dump-sass` on real
# output.  Measured with CUDA 13.2 on 2026-08-26, across every SM version
# libmc targets:
#
#            sm_80    sm_89    sm_90    sm_100
#   sm_owner   STG.E.STRONG.SYS       18       18       18       18
#              STG.E.64.STRONG.SYS     1        1        1        1
#              LDG.E.STRONG.GPU        1        1        1        1
#              MEMBAR.SC.SYS           6        6        6        6
#              REG                    32       38       32        32
#   store_dword STG.E.STRONG.SYS       1        1        1         1
#
# So the thresholds hold unchanged for every architecture.  sm_owner.cu is not
# sm_90-only: the system-scope store lowers identically back to sm_80.  The
# register count is NOT constant -- Ada needs 38 where the others need 32 --
# which is why the QMD's register count comes from the per-architecture blob.
# A future toolkit may lower differently: re-measure and update this table.
find_program(MC_NVCC nvcc PATHS /usr/local/cuda/bin)
find_program(MC_CUOBJDUMP cuobjdump PATHS /usr/local/cuda/bin)
mark_as_advanced(MC_NVCC MC_CUOBJDUMP)

# SM version each architecture's kernels are compiled for.  SASS is not
# portable across these, so every architecture gets its own cubin of every
# kernel.
set(sm_ampere sm_80)
set(sm_ampere_ga10x sm_86)
set(sm_ada sm_89)
set(sm_hopper sm_90)
set(sm_blackwell sm_100)

# sm_owner: -O2 so nvcc folds the DRF-derived constants into immediates.
# >= 19 system-scope strong stores: 16 pushbuffer method dwords + the 64-bit
# GPFIFO entry + USERD GPPut + the doorbell.  >= 1 GPU-scope strong load for
# the optional on-GPU semaphore poll (an earlier .relaxed.sys lowering became
# LDG.E.STRONG.SYS and spun on stale L1 forever).  >= 1 system-scope membar
# from __threadfence_system().
# Only an architecture with a BAR1 usermode aperture can ring a doorbell from the
# SM, so only those get an sm_owner header.
set(archs_sm_owner hopper)
set(opt_sm_owner -O2)
set(asserts_sm_owner
  "STG\\.E(\\.[0-9]+)?\\.STRONG\\.SYS:19"
  "LDG\\.E(\\.[0-9]+)?\\.STRONG\\.GPU:1"
  "MEMBAR\\.SC\\.SYS:1")
# store_dword: -O0 keeps the SASS a literal transcription of the source.  The
# single store must reach system scope, or it sits in L1: a doorbell would never
# be rung.
set(opt_store_dword -O0)
set(asserts_store_dword "STG\\.E(\\.[0-9]+)?\\.STRONG\\.SYS:1")

# copy: mc_copy_16 must load and store 16 bytes per access, or the kernel the
# alignment check chose is no wider than mc_copy_4.
set(asserts_copy "LDG\\.E\\.128:1" "STG\\.E\\.128:1")

if(MC_NVCC AND MC_CUOBJDUMP)
  set(headers "")
  foreach(arch IN LISTS MC_ARCHS)
    if(NOT sm_${arch})
      message(FATAL_ERROR "no SM version for ${arch}: add sm_${arch} to ${CMAKE_CURRENT_LIST_FILE}")
    endif()
    set(out "${PROJECT_SOURCE_DIR}/mc/arch/${arch}/copy_cubin.h")
    add_custom_command(OUTPUT "${out}"
      COMMAND bash "${PROJECT_SOURCE_DIR}/tools/gen_kernel_cubin.sh" "${MC_NVCC}"
              "${MC_CUOBJDUMP}" ${sm_${arch}} mc/stream/kernels/copy.cu "${out}"
              "${PROJECT_BINARY_DIR}/kernels" "--cubin -O3" ${asserts_copy}
      DEPENDS "${PROJECT_SOURCE_DIR}/mc/stream/kernels/copy.cu"
              "${PROJECT_SOURCE_DIR}/tools/gen_kernel_cubin.sh"
      VERBATIM)
    list(APPEND headers "${out}")
    # A build without the research paths embeds none of their kernels.
    if(NOT MC_ENABLE_EXPERIMENTAL)
      continue()
    endif()
    foreach(kernel sm_owner store_dword)
      if(DEFINED archs_${kernel} AND NOT arch IN_LIST archs_${kernel})
        continue()
      endif()
      set(out "${PROJECT_SOURCE_DIR}/mc/experimental/arch/${arch}/${kernel}_sass.h")
      add_custom_command(OUTPUT "${out}"
        COMMAND bash "${PROJECT_SOURCE_DIR}/tools/gen_kernel_sass.sh" "${MC_NVCC}"
                "${MC_CUOBJDUMP}" ${sm_${arch}} ${kernel} "${out}"
                "${PROJECT_BINARY_DIR}/kernels"
                "--cubin -lineinfo -Imc ${opt_${kernel}}"
                ${asserts_${kernel}}
        DEPENDS "${PROJECT_SOURCE_DIR}/mc/experimental/kernels/${kernel}.cu"
                "${PROJECT_SOURCE_DIR}/tools/gen_kernel_sass.sh"
        VERBATIM)
      list(APPEND headers "${out}")
    endforeach()
  endforeach()
  add_custom_target(kernels DEPENDS ${headers})
endif()
