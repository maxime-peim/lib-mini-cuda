# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# Sources, grouped by layer.  core/ and hal/ are architecture-neutral; driver/
# wraps the RM and UVM ioctl surfaces; arch/<name>/ holds per-architecture code;
# experimental/ holds the research paths.  mc/README.md describes each file.
set(core_srcs core/context.c core/alloc.c core/channel.c core/engine.c core/feature.c
    core/interop.c core/memcpy.c core/vaspace.c)
set(hal_srcs hal/submit.c hal/methods.c hal/registry.c hal/detect.c hal/cbuf.c)
# The driver layer links as one: rm.c and uvm.c issue their ioctls through
# mcl_ioctl, and mcl.c is built on both.
set(drv_srcs driver/rm.c driver/uvm.c driver/mcl.c)
set(exp_srcs experimental/compute.c experimental/sm_owner.c experimental/doorbell.c)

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

set(lib_srcs ${core_srcs} ${hal_srcs} ${drv_srcs} ${arch_srcs})
if(MC_ENABLE_EXPERIMENTAL)
  list(APPEND lib_srcs ${exp_srcs})
  set(experimental 1)
else()
  set(experimental 0)
endif()

# What every translation unit of the library sees, the unit tests that compile
# library sources directly included.  -Imc/include exposes only the public
# headers; mc/ is the library-internal root, so a TU says
# #include "internal/types.h" and the layer it reaches into shows at the include
# site.  MC_BUILDING_LIBMC turns on the MC_API visibility attribute.
add_library(mc_build_flags INTERFACE)
target_include_directories(mc_build_flags INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}" ${MC_SDK_INCLUDES})
target_compile_definitions(mc_build_flags INTERFACE
  MC_BUILDING_LIBMC MC_ENABLE_EXPERIMENTAL=${experimental} ${arch_defs})
target_compile_options(mc_build_flags INTERFACE -include "${MC_NV_CONFIG}"
  -Wall -Wno-unused-function $<$<BOOL:${MC_WERROR}>:-Werror>)

# The version script is the authority on what libmc exports.  Its MCL_<release>
# node is named after the driver release this build targets.
set(MC_NVIDIA_DRIVER_VERSION "${MC_NV_RELEASE}")
configure_file(libmc.map "${PROJECT_BINARY_DIR}/libmc.map" @ONLY)
set(LIBMC_MAP "${PROJECT_BINARY_DIR}/libmc.map" PARENT_SCOPE)

list(TRANSFORM lib_srcs PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
list(TRANSFORM arch_srcs PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(MC_LIB_SRCS "${lib_srcs}" PARENT_SCOPE)
set(MC_ARCH_SRCS "${arch_srcs}" PARENT_SCOPE)

# -fvisibility=hidden makes every symbol without MC_API library-private; the
# version script is the link-time half of the contract.  The SONAME is
# libmc.so.0, with libmc.so as the development symlink -lmc resolves through.
add_library(mc SHARED ${lib_srcs})
target_link_libraries(mc PRIVATE mc_build_flags)
target_include_directories(mc INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(mc PROPERTIES
  SOVERSION 0
  C_VISIBILITY_PRESET hidden
  LINK_DEPENDS "${PROJECT_BINARY_DIR}/libmc.map")
target_link_options(mc PRIVATE "LINKER:--version-script,${PROJECT_BINARY_DIR}/libmc.map")
