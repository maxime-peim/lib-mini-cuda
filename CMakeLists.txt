# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.24)

# Assertions guard the library's internal invariants, so no build type defines
# NDEBUG: the default keeps CMake's optimisation and debug info without it.
set(CMAKE_C_FLAGS_RELWITHDEBINFO_INIT "-O2 -g")
set(CMAKE_C_FLAGS_RELEASE_INIT "-O2")
project(libmc VERSION 0.1.0 LANGUAGES C)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

include(compat/nvidia.cmake)
mc_nvidia_src(${MC_NVIDIA_VERSION} "${PROJECT_SOURCE_DIR}" default_src)

set(NVIDIA_SRC "${default_src}" CACHE PATH
  "open-gpu-kernel-modules tree of the driver release to build for")
option(MC_ALLOW_UNTESTED_DRIVER "Allow an NVIDIA_SRC release outside MC_NVIDIA_VERIFIED" OFF)
option(MC_ENABLE_EXPERIMENTAL "Build the experimental research paths into libmc" ON)
option(MC_WERROR "Treat compiler warnings as errors" OFF)
file(GLOB arch_dirs LIST_DIRECTORIES true RELATIVE "${PROJECT_SOURCE_DIR}/mc/arch"
     "${PROJECT_SOURCE_DIR}/mc/arch/*")
set(MC_ARCHS "${arch_dirs}" CACHE STRING
  "Architecture backends to build (default: every directory under mc/arch)")

# Every build writes compile_commands.json for clangd and other tools.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib")

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(LibmcNvidia)
include(LibmcKernels)

add_subdirectory(mc)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

# Gates that build the library again in trees of their own: against every
# verified driver release, and with each architecture backend alone.
foreach(check drivers arch_solo)
  string(REPLACE "_" "-" name "check-${check}")
  add_custom_target(${name}
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
            "-DWORK_DIR=${PROJECT_BINARY_DIR}/${check}" "-DGENERATOR=${CMAKE_GENERATOR}"
            "-DCC=${CMAKE_C_COMPILER}" "-DNVIDIA_SRC=${NVIDIA_SRC}" "-DARCHS=${MC_ARCHS}"
            -P "${PROJECT_SOURCE_DIR}/cmake/check_${check}.cmake"
    USES_TERMINAL VERBATIM)
endforeach()
