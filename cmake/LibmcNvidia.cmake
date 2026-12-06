# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# libmc consumes private RM/UVM ABI definitions from the exact official driver
# release it is built for.  This refuses a missing tree, and a release outside
# the verified set unless MC_ALLOW_UNTESTED_DRIVER is on; the runtime repeats
# the check against the loaded nvidia.ko before initialization.  Then
# tools/nvidia_conftest.sh probes the tree and writes mc_nv_config.h:
# MC_NVIDIA_DRIVER_VERSION, and one MC_NV_HAVE_* macro per source-level
# difference between releases.  Both run at configure time, again whenever the
# tree's version.mk or the probe script changes.
#
# Sets:
#   MC_NV_RELEASE     the release NVIDIA_SRC holds
#   MC_NV_CONFIG      the generated header, force-included by mc_build_flags
#   MC_SDK_INCLUDES   the driver's SDK, RM and UVM include directories
set(version_mk "${NVIDIA_SRC}/version.mk")
if(NOT EXISTS "${version_mk}")
  message(FATAL_ERROR "NVIDIA driver sources not found at ${NVIDIA_SRC}\n"
    "From the repository root, run:\n"
    "  git submodule update --init --depth 1 third_party/open-gpu-kernel-modules")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${version_mk}" "${PROJECT_SOURCE_DIR}/tools/nvidia_conftest.sh")

file(STRINGS "${version_mk}" line REGEX "^NVIDIA_VERSION[ \t]*=" LIMIT_COUNT 1)
string(REGEX REPLACE "^NVIDIA_VERSION[ \t]*=[ \t]*" "" MC_NV_RELEASE "${line}")
list(GET MC_NVIDIA_VERIFIED 0 first)
list(GET MC_NVIDIA_VERIFIED -1 last)
if(NOT MC_NV_RELEASE IN_LIST MC_NVIDIA_VERIFIED)
  if(NOT MC_ALLOW_UNTESTED_DRIVER OR NOT MC_NV_RELEASE)
    if(NOT MC_NV_RELEASE)
      set(MC_NV_RELEASE "an unknown version")
    endif()
    message(FATAL_ERROR "libmc is verified against the NVIDIA releases in "
      "MC_NVIDIA_VERIFIED (compat/nvidia.cmake: ${first} .. ${last}), but NVIDIA_SRC "
      "contains ${MC_NV_RELEASE}.  To build for that release anyway, configure with "
      "-DMC_ALLOW_UNTESTED_DRIVER=ON.")
  endif()
  message(WARNING "building for NVIDIA ${MC_NV_RELEASE}; this revision is verified only "
    "against the releases in MC_NVIDIA_VERIFIED (compat/nvidia.cmake).")
endif()

set(MC_SDK_INCLUDES
  "${NVIDIA_SRC}/src/common/sdk/nvidia/inc"
  "${NVIDIA_SRC}/src/common/sdk/nvidia/inc/class"
  "${NVIDIA_SRC}/src/common/sdk/nvidia/inc/alloc"
  "${NVIDIA_SRC}/src/nvidia/arch/nvalloc/unix/include"
  "${NVIDIA_SRC}/src/common/inc"
  "${NVIDIA_SRC}/src/nvidia/inc"
  "${NVIDIA_SRC}/kernel-open/nvidia-uvm"
  "${NVIDIA_SRC}/kernel-open/common/inc")

set(MC_NV_CONFIG "${PROJECT_BINARY_DIR}/mc_nv_config.h")
list(TRANSFORM MC_SDK_INCLUDES PREPEND "-I" OUTPUT_VARIABLE include_flags)
execute_process(
  COMMAND bash "${PROJECT_SOURCE_DIR}/tools/nvidia_conftest.sh" "${NVIDIA_SRC}"
          "${MC_NV_CONFIG}" "${CMAKE_C_COMPILER}" ${include_flags}
  RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "tools/nvidia_conftest.sh failed for ${NVIDIA_SRC}")
endif()
