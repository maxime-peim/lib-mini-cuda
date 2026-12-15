# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# Sources, one directory per owner, in include order: base < driver < hal < arch
# < gpu < context < memory < channel < stream < module, with context/'s sources
# above them all.  hal/ and everything from gpu/ up is architecture-neutral;
# arch/<name>/ holds per-architecture code; experimental/ holds the research
# paths.  mc/README.md describes each file.
set(layer_srcs base/status.c gpu/init.c gpu/process.c gpu/acquire.c gpu/host_share.c gpu/device.c gpu/device_table.c gpu/feature.c
    gpu/vaspace.c memory/alloc.c memory/block.c memory/advise.c memory/meminfo.c
    memory/pointer.c memory/ptr_index.c memory/pool/mempool.c memory/pool/mempool_share.c
    channel/channel.c channel/engine.c channel/pool.c channel/submit.c channel/sync.c stream/stream.c stream/props.c stream/memcpy.c
    stream/memops.c stream/timing.c
    stream/prefetch.c stream/hostfn.c stream/mempool_marks.c stream/pool.c module/cubin.c module/module.c context/context.c
    context/free.c context/interop.c context/primary.c context/current.c)
set(hal_srcs hal/methods.c hal/registry.c hal/detect.c hal/launch.c)
# The driver layer links as one: the rm files and uvm.c issue their ioctls through
# mcl_ioctl, and mcl.c is built on them.
set(drv_srcs base/log.c driver/rm.c driver/rm_memory.c driver/rm_channel.c
    driver/rm_info.c driver/uvm.c driver/mcl.c)
set(exp_srcs experimental/compute.c experimental/sm_owner.c experimental/doorbell.c
    experimental/ext.c experimental/cbuf.c experimental/carrier.c
    experimental/carrier_vas.c experimental/carrier_channel.c experimental/wait.c)

# Some backends carry only a descriptor and share another architecture's
# implementation: Ada and GA10x both use Ampere's ops table and QMD V03 builder.
# Selecting one without ampere must still compile those, or the library links
# with mc_arch_ampere_ops undefined -- which a shared library tolerates, so it
# builds cleanly and only fails when something links against it.  A
# shared-but-unselected directory contributes everything except its
# backend.c, so its descriptor is not linked and it gets no MC_HAVE_ARCH_
# define: sharing an implementation must not register a backend nobody asked
# for.  hal/registry.c compiles in exactly the backends with a define.
set(shares_ada ampere)
set(shares_ampere_ga10x ampere)
set(arch_srcs "")
set(arch_defs "")
set(shared "")
foreach(arch IN LISTS MC_ARCHS)
  if(NOT IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/arch/${arch}")
    message(FATAL_ERROR "MC_ARCHS names ${arch}, which has no mc/arch/${arch}")
  endif()
  file(GLOB srcs RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "arch/${arch}/*.c")
  list(APPEND arch_srcs ${srcs})
  string(TOUPPER "${arch}" upper)
  list(APPEND arch_defs MC_HAVE_ARCH_${upper}=1)
  list(APPEND shared ${shares_${arch}})
endforeach()
list(REMOVE_DUPLICATES shared)
list(REMOVE_ITEM shared ${MC_ARCHS})
foreach(arch IN LISTS shared)
  file(GLOB srcs RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "arch/${arch}/*.c")
  list(REMOVE_ITEM srcs "arch/${arch}/backend.c")
  list(APPEND arch_srcs ${srcs})
endforeach()

# Each selected architecture's embedded kernels, for the research paths.
set(kernel_srcs experimental/kernels.c)
list(APPEND exp_srcs experimental/features.c)
foreach(arch IN LISTS MC_ARCHS)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/experimental/arch/${arch}/kernels.c")
    list(APPEND kernel_srcs "experimental/arch/${arch}/kernels.c")
  endif()
endforeach()
list(APPEND exp_srcs ${kernel_srcs})

set(lib_srcs ${layer_srcs} ${hal_srcs} ${drv_srcs} ${arch_srcs})
if(MC_ENABLE_EXPERIMENTAL)
  list(APPEND lib_srcs ${exp_srcs})
  set(experimental 1)
else()
  set(experimental 0)
endif()

# What every translation unit of the library sees, the unit tests that compile
# library sources directly included.  -Imc/include exposes only the public
# headers; mc/ is the library-internal root, so a TU says
# #include "context/context.h" and the layer it reaches into shows at the include
# site.  MC_BUILDING_LIBMC turns on the MC_API visibility attribute.
add_library(mc_build_flags INTERFACE)
find_package(Threads REQUIRED)
target_link_libraries(mc_build_flags INTERFACE Threads::Threads)
target_include_directories(mc_build_flags INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}")
# The driver release's own headers are NVIDIA's code, not ours: SYSTEM, so
# their warnings (615.71.09's cl00de.h has an unused parameter) are not ours
# to fail on, as for the parity targets (tests/CMakeLists.txt).
target_include_directories(mc_build_flags SYSTEM INTERFACE ${MC_SDK_INCLUDES})
target_compile_definitions(mc_build_flags INTERFACE
  MC_BUILDING_LIBMC MC_ENABLE_EXPERIMENTAL=${experimental} ${arch_defs})
target_compile_options(mc_build_flags INTERFACE -include "${MC_NV_CONFIG}")

# The version script is the authority on what libmc exports, written from
# api.tsv, which names the libcuda functions each symbol replaces, and the
# nodes in libmc.map.in.  Its MCL_<release> node is named after the driver
# release this build targets.
include(LibmcApi)
mc_generate_map("${CMAKE_CURRENT_SOURCE_DIR}/api.tsv" "${CMAKE_CURRENT_SOURCE_DIR}/libmc.map.in"
                "${PROJECT_BINARY_DIR}/libmc.map" "${MC_NV_RELEASE}")
set(LIBMC_MAP "${PROJECT_BINARY_DIR}/libmc.map" PARENT_SCOPE)

list(TRANSFORM lib_srcs PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
# UVM's CPU processor UUID is defined in a source file, not a header, so the
# release's own definition is compiled in rather than transcribed.
list(APPEND lib_srcs "${NVIDIA_SRC}/kernel-open/nvidia-uvm/nvCpuUuid.c")
list(TRANSFORM arch_srcs PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(MC_LIB_SRCS "${lib_srcs}" PARENT_SCOPE)
set(MC_ARCH_SRCS "${arch_srcs}" PARENT_SCOPE)
# The research features, which gpu/feature.c asks in their build, and the
# embedded kernels' tables with the constant bank they describe.
if(MC_ENABLE_EXPERIMENTAL)
  set(MC_RESEARCH_FEATURE_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/experimental/features.c" PARENT_SCOPE)
  list(TRANSFORM kernel_srcs PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/" OUTPUT_VARIABLE kernel_paths)
  set(MC_KERNEL_TABLE_SRCS ${kernel_paths} "${CMAKE_CURRENT_SOURCE_DIR}/experimental/cbuf.c"
      PARENT_SCOPE)
endif()

# -fvisibility=hidden makes every symbol without MC_API library-private; the
# version script is the link-time half of the contract.  The SONAME is
# libmc.so.0, with libmc.so as the development symlink -lmc resolves through.
add_library(mc SHARED ${lib_srcs})
target_link_libraries(mc PRIVATE mc_build_flags)
mc_set_compile_options(mc)
target_include_directories(mc INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(mc PROPERTIES
  SOVERSION 0
  C_VISIBILITY_PRESET hidden
  LINK_DEPENDS "${PROJECT_BINARY_DIR}/libmc.map")
target_link_options(mc PRIVATE "LINKER:--version-script,${PROJECT_BINARY_DIR}/libmc.map")
