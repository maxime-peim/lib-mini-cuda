# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode: cmake -DVER=<release>|all -P cmake/fetch_driver.cmake
# Fetches a verified release's driver source into third_party/nvidia/<release>
# (the default release is the submodule), and refuses a tree that is not at the
# upstream commit compat/nvidia.cmake records for it.
cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH root)
include("${root}/compat/nvidia.cmake")
if(NOT VER)
  message(FATAL_ERROR "usage: cmake -DVER=<release>|all -P cmake/fetch_driver.cmake")
endif()
set(versions "${VER}")
if(VER STREQUAL "all")
  set(versions ${MC_NVIDIA_VERIFIED})
endif()

foreach(v IN LISTS versions)
  if(NOT DEFINED MC_NVIDIA_COMMIT_${v})
    message(FATAL_ERROR "${v} is not in MC_NVIDIA_VERIFIED (compat/nvidia.cmake)")
  endif()
  mc_nvidia_src(${v} "${root}" dir)
  if(v STREQUAL MC_NVIDIA_VERSION)
    set(fetch git submodule update --init --depth 1 third_party/open-gpu-kernel-modules)
  elseif(NOT IS_DIRECTORY "${dir}/.git")
    set(fetch git -c advice.detachedHead=false clone -q --depth 1 --branch ${v}
        https://github.com/NVIDIA/open-gpu-kernel-modules.git "${dir}")
  else()
    set(fetch "")
  endif()
  if(fetch)
    execute_process(COMMAND ${fetch} WORKING_DIRECTORY "${root}" COMMAND_ERROR_IS_FATAL ANY)
  endif()
  execute_process(COMMAND git -C "${dir}" rev-parse HEAD OUTPUT_VARIABLE actual
                  OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  if(NOT actual STREQUAL MC_NVIDIA_COMMIT_${v})
    message(FATAL_ERROR "${dir} is at ${actual}; ${v} is recorded as ${MC_NVIDIA_COMMIT_${v}}")
  endif()
  message(STATUS "NVIDIA ${v} at ${actual}")
endforeach()
