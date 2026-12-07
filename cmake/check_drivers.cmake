# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by the check-drivers target.
#   SOURCE_DIR  repository root
#   WORK_DIR    where each release gets its own build tree
#   GENERATOR   the CMake generator to configure them with
#   CC          the C compiler
# Builds the library and the programs and runs the host gates against every
# verified release.  Then names any probe that reads the same on every
# release: nothing in the window needs it any more, so it and its #if can go.
include("${SOURCE_DIR}/compat/nvidia.cmake")

function(run)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "failed: ${ARGN}")
  endif()
endfunction()

set(configs "")
foreach(v IN LISTS MC_NVIDIA_VERIFIED)
  mc_nvidia_src(${v} "${SOURCE_DIR}" src)
  if(NOT EXISTS "${src}/version.mk")
    message(FATAL_ERROR "NVIDIA ${v} is not fetched; run: "
      "cmake -DVER=${v} -P cmake/fetch_driver.cmake")
  endif()
  message(STATUS "=== NVIDIA ${v}")
  set(build "${WORK_DIR}/${v}")
  run("${CMAKE_COMMAND}" -S "${SOURCE_DIR}" -B "${build}" -G "${GENERATOR}"
      "-DCMAKE_C_COMPILER=${CC}" "-DNVIDIA_SRC=${src}")
  run("${CMAKE_COMMAND}" --build "${build}" --parallel)
  run("${CMAKE_CTEST_COMMAND}" --test-dir "${build}" --output-on-failure)
  list(APPEND configs "${build}/mc_nv_config.h")
endforeach()

set(probes "")
foreach(config IN LISTS configs)
  file(STRINGS "${config}" lines REGEX "^#define MC_NV_HAVE_")
  foreach(line IN LISTS lines)
    string(REGEX MATCH "MC_NV_HAVE_[A-Z0-9_]*" probe "${line}")
    list(APPEND probes ${probe})
    list(APPEND values_${probe} "${line}")
  endforeach()
endforeach()
list(REMOVE_DUPLICATES probes)
foreach(probe IN LISTS probes)
  list(REMOVE_DUPLICATES values_${probe})
  list(LENGTH values_${probe} n)
  if(n EQUAL 1)
    message(NOTICE "NOTE: ${probe} reads the same on every verified release; remove the "
      "probe and its #if unless an untested release still needs it.")
  endif()
endforeach()
list(LENGTH MC_NVIDIA_VERIFIED n)
list(GET MC_NVIDIA_VERIFIED 0 first)
list(GET MC_NVIDIA_VERIFIED -1 last)
message(STATUS "OK      ${n} releases, ${first} .. ${last}")
