# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
#
# The examples: short programs on the stable API, one per thing a reader
# wants to do.  Each builds as example_<name> beside the other programs, runs
# in the integration matrix (tools/run_mc_tests.py), and is shown on the
# documentation site's examples page (tools/docs.py), so what readers copy is
# code that compiles and passed on a GPU.
file(GLOB examples CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.c")
foreach(src IN LISTS examples)
  get_filename_component(name "${src}" NAME_WE)
  add_executable(example_${name} "${src}")
  mc_set_compile_options(example_${name})
  target_link_libraries(example_${name} PRIVATE mc)
endforeach()

# kernel.c's cubin, one per enabled architecture; without nvcc its matrix cell
# skips.
if(MC_NVCC)
  foreach(arch IN LISTS MC_ARCHS)
    set(cubin "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/vec_add.${sm_${arch}}.cubin")
    add_custom_command(OUTPUT "${cubin}"
      COMMAND "${MC_NVCC}" -cubin -O3 -arch=${sm_${arch}} -o "${cubin}"
              "${CMAKE_CURRENT_SOURCE_DIR}/vec_add.cu"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vec_add.cu" VERBATIM)
    list(APPEND cubins "${cubin}")
  endforeach()
  add_custom_target(example-kernels ALL DEPENDS ${cubins})
endif()
