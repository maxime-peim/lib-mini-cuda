# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by the check-arch-solo target.
#   SOURCE_DIR  repository root
#   WORK_DIR    where each architecture gets its own build tree
#   GENERATOR   the CMake generator to configure them with
#   CC          the C compiler
#   NVIDIA_SRC  the driver tree of the build that runs the check
#   ARCHS       the architectures to try, one at a time
# MC_ARCHS exists so a deployment can carry one architecture, and a backend
# that shares another's implementation breaks that silently: a shared library
# tolerates undefined symbols, so the trimmed build succeeds and only fails when
# something links against it.  Ada and GA10x did exactly that.  So each
# architecture is built alone and its library must leave no mc_* undefined.
set(failed FALSE)
foreach(arch IN LISTS ARCHS)
  set(build "${WORK_DIR}/${arch}")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${SOURCE_DIR}" -B "${build}" -G "${GENERATOR}"
            "-DCMAKE_C_COMPILER=${CC}" "-DNVIDIA_SRC=${NVIDIA_SRC}" "-DMC_ARCHS=${arch}"
            -DBUILD_TESTING=OFF
    OUTPUT_QUIET RESULT_VARIABLE status)
  if(status EQUAL 0)
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${build}" --target mc --parallel
                    OUTPUT_FILE "${build}/build.log" ERROR_FILE "${build}/build.log"
                    RESULT_VARIABLE status)
  endif()
  if(NOT status EQUAL 0)
    message(NOTICE "  FAIL    MC_ARCHS=${arch} did not build; see ${build}/build.log")
    set(failed TRUE)
    continue()
  endif()
  execute_process(COMMAND nm -D --undefined-only "${build}/lib/libmc.so.0"
                  OUTPUT_VARIABLE undefined)
  string(REGEX MATCHALL "[^\n]* mc_[^\n]*" undefined "${undefined}")
  if(undefined)
    list(JOIN undefined "\n            " report)
    message(NOTICE "  FAIL    MC_ARCHS=${arch}: library has undefined mc_* symbols:\n"
      "            ${report}\n          share its implementation in mc/CMakeLists.txt")
    set(failed TRUE)
  else()
    message(NOTICE "  OK      MC_ARCHS=${arch} builds standalone")
  endif()
endforeach()
if(failed)
  message(FATAL_ERROR "check-arch-solo failed")
endif()
