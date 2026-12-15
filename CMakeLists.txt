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
option(MC_WERROR "Treat compiler warnings as errors" ON)
file(GLOB arch_dirs LIST_DIRECTORIES true RELATIVE "${PROJECT_SOURCE_DIR}/mc/arch"
     "${PROJECT_SOURCE_DIR}/mc/arch/*")
set(MC_ARCHS "${arch_dirs}" CACHE STRING
  "Architecture backends to build (default: every directory under mc/arch)")

# Every build writes compile_commands.json for clangd and other tools.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# C23 without compiler extensions for everything built here.  The public headers
# themselves stay C11 and C++, so consumers need neither.
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib")

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(LibmcCompile)
include(LibmcNvidia)
include(LibmcKernels)

add_subdirectory(mc)
add_subdirectory(examples)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
include(LibmcPython)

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

# format rewrites the C/CUDA sources in place; format-check fails on any
# difference, on any include that breaks the layering (cmake/includes.cmake), on
# the style rules clang-format cannot express (cmake/style.cmake), on the naming
# rules (cmake/names.cmake), on documentation names that exist nowhere in the
# sources (cmake/docnames.cmake) and on a malformed measured-value marker
# (cmake/measured.cmake).  The version is pinned, because each clang-format
# release lays some code out differently: an installed clang-format is used only when
# it is that version, and uvx fetches it otherwise.
set(MC_CLANG_FORMAT_VERSION 23.1.5)
find_program(MC_CLANG_FORMAT clang-format)
find_program(MC_UVX uvx)
mark_as_advanced(MC_CLANG_FORMAT MC_UVX)
set(clang_format "")
if(MC_CLANG_FORMAT)
  execute_process(COMMAND "${MC_CLANG_FORMAT}" --version OUTPUT_VARIABLE installed)
  if(installed MATCHES "version ${MC_CLANG_FORMAT_VERSION}( |\n|$)")
    set(clang_format "${MC_CLANG_FORMAT}")
  endif()
endif()
if(NOT clang_format AND MC_UVX)
  set(clang_format "${MC_UVX};clang-format==${MC_CLANG_FORMAT_VERSION}")
endif()
if(NOT clang_format)
  message(STATUS "format targets disabled: need clang-format ${MC_CLANG_FORMAT_VERSION} or uvx")
endif()
if(clang_format)
  foreach(check OFF ON)
    if(check)
      set(name format-check)
    else()
      set(name format)
    endif()
    set(checks "")
    if(check)
      foreach(script includes style names docnames measured)
        list(APPEND checks COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                                   -P "${PROJECT_SOURCE_DIR}/cmake/${script}.cmake")
      endforeach()
    endif()
    add_custom_target(${name}
      COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
              "-DCLANG_FORMAT=${clang_format}" "-DCHECK=${check}"
              -P "${PROJECT_SOURCE_DIR}/cmake/format.cmake"
      ${checks}
      VERBATIM)
  endforeach()
endif()
