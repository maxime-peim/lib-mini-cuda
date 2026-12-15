# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

set(mc "${PROJECT_SOURCE_DIR}/mc")

# Integration programs: every tests/mc/*.c but the *_helpers.c translation
# units, which are linked into each.  They link libmc like any consumer; the
# SDK include paths are only for the mcl.h consumers, whose structs are the
# driver release's own.  Run on a GPU by tools/run_mc_tests.py.
file(GLOB helpers CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mc/*_helpers.c")
file(GLOB programs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mc/*.c")
list(REMOVE_ITEM programs ${helpers})
# A program built on the experimental API has nothing to run without it.
if(NOT MC_ENABLE_EXPERIMENTAL)
  foreach(src IN LISTS programs)
    file(STRINGS "${src}" experimental REGEX "#include <mc/mc_experimental\\.h>")
    if(experimental)
      list(REMOVE_ITEM programs "${src}")
    endif()
  endforeach()
endif()
add_custom_target(mc-all)

# Test kernels for mc_kernel_demo, one cubin per enabled architecture, next to
# the programs.  Built only where nvcc is; the demo's matrix cell skips
# without them.
if(MC_NVCC)
  set(kernels_src "${CMAKE_CURRENT_SOURCE_DIR}/kernels/mc_test_kernels.cu")
  foreach(arch IN LISTS MC_ARCHS)
    set(cubin "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mc_test_kernels.${sm_${arch}}.cubin")
    add_custom_command(OUTPUT "${cubin}"
      COMMAND "${MC_NVCC}" -cubin -O3 -arch=${sm_${arch}} -o "${cubin}" "${kernels_src}"
      DEPENDS "${kernels_src}" VERBATIM)
    list(APPEND test_cubins "${cubin}")
  endforeach()
  add_custom_target(mc-test-kernels ALL DEPENDS ${test_cubins})
  add_dependencies(mc-all mc-test-kernels)
endif()
foreach(src IN LISTS programs)
  get_filename_component(name "${src}" NAME_WE)
  add_executable(${name} "${src}" ${helpers})
  target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/mc")
  target_include_directories(${name} SYSTEM PRIVATE ${MC_SDK_INCLUDES})
  target_compile_definitions(${name} PRIVATE
    MC_ENABLE_EXPERIMENTAL=$<BOOL:${MC_ENABLE_EXPERIMENTAL}>)
  mc_set_compile_options(${name})
  target_link_libraries(${name} PRIVATE mc)
  add_dependencies(mc-all ${name})
endforeach()

# Parity twins: libcuda-research's probes rewritten against libmc, one
# program per tests/parity/twins/<family>/<probe>.c, each with the tracer that
# records its driver calls (tests/parity/twins/tracer.c).  tools/parity.py runs them
# on a GPU and holds their calls and results to libcuda's.
file(GLOB parity_twins CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/parity/twins/*/*.c")
list(FILTER parity_twins EXCLUDE REGEX "/twins/include/")
# The module twins' kernels, one cubin per enabled architecture, embedded in
# a generated <kernel>_cubins.h (tools/embed_cubins.py) from which the twin
# loads the GPU's own.  Without nvcc there are none, and no module twins.
set(parity_gen "${CMAKE_CURRENT_BINARY_DIR}/parity/include")
set(parity_kernels "${CMAKE_CURRENT_SOURCE_DIR}/parity/twins/module/kernels")
# Stream twins that launch the module kernels: they need the same generated cubins.
set(parity_kernel_twins stream/blocking_order stream/destroy_order stream/per_thread)
if(MC_NVCC)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  file(MAKE_DIRECTORY "${parity_gen}")
  foreach(kernel kern fault)
    set(pairs)
    set(cubins)
    foreach(arch IN LISTS MC_ARCHS)
      set(cubin "${CMAKE_CURRENT_BINARY_DIR}/parity/${kernel}.${sm_${arch}}.cubin")
      string(REPLACE "sm_" "" sm "${sm_${arch}}")
      add_custom_command(OUTPUT "${cubin}"
        COMMAND "${MC_NVCC}" -cubin -O1 -arch=${sm_${arch}} -o "${cubin}" "${parity_kernels}/${kernel}.cu"
        DEPENDS "${parity_kernels}/${kernel}.cu" VERBATIM)
      list(APPEND pairs "${sm}=${cubin}")
      list(APPEND cubins "${cubin}")
    endforeach()
    add_custom_command(OUTPUT "${parity_gen}/${kernel}_cubins.h"
      COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/embed_cubins.py"
              "${parity_gen}/${kernel}_cubins.h" ${kernel} ${pairs}
      DEPENDS "${PROJECT_SOURCE_DIR}/tools/embed_cubins.py" ${cubins} VERBATIM)
    list(APPEND parity_cubin_headers "${parity_gen}/${kernel}_cubins.h")
  endforeach()
  add_custom_target(parity-cubins DEPENDS ${parity_cubin_headers})
else()
  list(FILTER parity_twins EXCLUDE REGEX "/twins/module/")
  foreach(twin IN LISTS parity_kernel_twins)
    list(FILTER parity_twins EXCLUDE REGEX "/twins/${twin}\\.c$")
  endforeach()
endif()
add_library(parity_tracer OBJECT parity/twins/tracer.c)
target_include_directories(parity_tracer PRIVATE parity/twins/include)
target_include_directories(parity_tracer SYSTEM PRIVATE ${MC_SDK_INCLUDES})
mc_set_compile_options(parity_tracer)
foreach(src IN LISTS parity_twins)
  get_filename_component(name "${src}" NAME_WE)
  get_filename_component(dir "${src}" DIRECTORY)
  get_filename_component(family "${dir}" NAME)
  set(target parity_${family}_${name})
  add_executable(${target} "${src}")
  target_include_directories(${target} PRIVATE parity/twins/include "${dir}")
  if(family STREQUAL "module" OR "${family}/${name}" IN_LIST parity_kernel_twins)
    target_include_directories(${target} SYSTEM PRIVATE "${parity_gen}")
    add_dependencies(${target} parity-cubins)
  endif()
  target_include_directories(${target} SYSTEM PRIVATE ${MC_SDK_INCLUDES})
  mc_set_compile_options(${target})
  # The tracer's ioctl, mmap and munmap must be what libmc's calls resolve to.
  target_link_libraries(${target} PRIVATE mc parity_tracer dl)
  target_link_options(${target} PRIVATE LINKER:--export-dynamic)
  set_target_properties(${target} PROPERTIES OUTPUT_NAME ${name}
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/parity/${family}")
  add_dependencies(mc-all ${target})
endforeach()

# The clang analyzer over every twin this build has (the module twins read
# their generated cubins).  Its dead-store check finds a status assigned and
# never read, which the result comparison cannot see: the call's failure
# would go unnoticed.
find_program(MC_CLANG clang)
if(MC_CLANG)
  list(TRANSFORM MC_SDK_INCLUDES PREPEND "-I" OUTPUT_VARIABLE parity_sdk_flags)
  list(JOIN parity_twins " " parity_twin_list)
  add_test(NAME parity-analyze
    COMMAND bash -c "fail=0; for f in $3; do \"$0\" -std=c23 --analyze -Xclang -analyzer-werror \
                       -I\"$1/include\" -I\"$2\" -I\"$4\" \"\${@:5}\" \"$f\" -o /dev/null || fail=1; done; exit $fail"
            "${MC_CLANG}" "${CMAKE_CURRENT_SOURCE_DIR}/parity/twins" "${mc}/include" "${parity_twin_list}"
            "${parity_gen}" ${parity_sdk_flags})
endif()

# Unit tests.  Each links the library sources it needs directly, not the .so,
# and interposes libc entry points with --wrap, so the suite runs without a GPU,
# root or /dev/nvidia*.  Adding tests/unit/foo.c is enough to get it built and
# run; a test that needs other sources or wraps says so below.  "none" wraps
# nothing: a test that links driver code but never calls into it still needs
# --wrap suppressed, or the linker demands a __wrap_ioctl it has no reason to
# define.
set(rm_srcs ${mc}/base/log.c ${mc}/driver/rm.c ${mc}/driver/rm_memory.c
    ${mc}/driver/rm_channel.c ${mc}/driver/rm_info.c ${mc}/driver/uvm.c ${mc}/driver/mcl.c
    "${NVIDIA_SRC}/kernel-open/nvidia-uvm/nvCpuUuid.c")
# Every backend the build enables, plus what their descriptors reach into, so
# adding a backend does not mean editing the tests that touch the registry.
set(backend_srcs ${MC_ARCH_SRCS} ${rm_srcs})

set(srcs_mc_rm_version_test ${rm_srcs})
set(srcs_mc_meminfo_test ${mc}/memory/meminfo.c ${mc}/gpu/process.c ${rm_srcs})
set(srcs_mc_lce_selection_test ${mc}/channel/engine.c ${rm_srcs})
set(wrap_mc_init_version_test open ioctl close)
set(srcs_mc_channel_alloc_params_test ${rm_srcs})
set(srcs_mc_device_block_params_test ${rm_srcs})
set(srcs_mcl_test ${rm_srcs})
set(wrap_mcl_test ioctl open close)
set(wrap_mc_methods_test none)
set(srcs_mc_methods_test ${mc}/hal/methods.c ${backend_srcs})
# In a research build the test gives the features its own kernels, so it
# does not depend on which architectures MC_ARCHS built.
if(MC_ENABLE_EXPERIMENTAL)
  set(wrap_mc_feature_test mc__kernels_for)
else()
  set(wrap_mc_feature_test none)
endif()
set(srcs_mc_feature_test ${mc}/gpu/feature.c ${MC_RESEARCH_FEATURE_SRCS} ${rm_srcs})
set(wrap_mc_device_table_test none)
set(srcs_mc_device_table_test ${mc}/gpu/device_table.c)
set(wrap_mc_arch_desc_test none)
set(srcs_mc_arch_desc_test ${backend_srcs} ${mc}/hal/registry.c ${MC_KERNEL_TABLE_SRCS})
set(srcs_mc_arch_detect_test ${mc}/hal/detect.c ${mc}/hal/registry.c ${backend_srcs})
set(wrap_mc_qmd_test none)
set(srcs_mc_qmd_test ${mc}/arch/ampere/qmd_v03.c ${mc}/arch/hopper/qmd_v04.c)
set(wrap_mc_launch_test none)
set(srcs_mc_launch_test ${mc}/hal/launch.c ${backend_srcs})
set(args_mc_module_test "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mc_test_kernels.sm_86.cubin"
                        "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mc_test_kernels.sm_90.cubin")
# Fake channels: links the library but issues no ioctl.
set(wrap_mc_fault_test none)
set(wrap_mc_submit_test none)
set(wrap_mc_pool_pick_test none)
set(wrap_mc_stream_order_test none)
# The worker of host functions: the process and fault checks, the stream's release and the
# channel wait are the fakes (tests/unit/mc_hostfn_test.c).
set(wrap_mc_hostfn_test mc__process_state mc__ctx_fault mc__stream_release mc__channel_wait
    mc__prefetch_take_cell)
# stream/props.c alone: the flag, priority, id and attribute-slot rules, no ioctl.
set(srcs_mc_stream_props_test ${mc}/stream/props.c)
set(wrap_mc_stream_props_test none)
set(wrap_mc_userd_addr_test none)
set(srcs_mc_userd_addr_test ${backend_srcs} ${mc}/hal/registry.c)
# Plain mmap bookkeeping: links the library but issues no ioctl.
set(wrap_mc_va_pool_test none)
set(wrap_mc_alloc_table_test none)
set(wrap_mc_pointer_test none)
set(wrap_mc_memcpy_sm_test none)
# context/primary.c alone: the test defines the build, teardown and device count.
set(srcs_mc_primary_ctx_test ${mc}/context/primary.c)
set(wrap_mc_primary_ctx_test none)
# context/current.c alone: the test defines the worker check it calls.
set(srcs_mc_current_ctx_test ${mc}/context/current.c)
set(wrap_mc_current_ctx_test none)
# base/page.h alone: no library sources.
set(srcs_mc_memblock_test "")
set(wrap_mc_memblock_test none)
set(wrap_mc_host_register_test mc__rm_alloc_os_descriptor_at mc__rm_alloc_os_descriptor_io_at
    mc__uvm_map_buffer_range_at mc__uvm_free_range mc__rm_free_handle)
set(wrap_mc_prefetch_test mc__uvm_migrate mc__uvm_discard mc__va_pool_reserve mc__va_pool_unmap
    mc__uvm_alloc_semaphore_pool mc__va_window_back mc__uvm_validate_va_range mc__uvm_free_range)
set(wrap_mc_mempool_test mc__rm_fb_heap mc__va_window_reserve mc__va_window_release mc__va_pool_end
    mc__uvm_create_external_range_at mc__rm_alloc_device_block mc__uvm_map_external_allocation_at
    mc__uvm_unmap_buffer mc__rm_free_handle mc__uvm_free_range mc__rm_export_object_info
    mc__rm_import_objects mc__rm_objects_are_duplicates mc__va_pool_reserve mc__va_pool_unmap
    mc__rm_alloc_sysmem_block_at mc__rm_unmap_memory mc__uvm_map_buffer_range_at mc__gpu_count
    mc__gpu_peer_link mc__gpu_peer_unlink)
set(wrap_mc_advise_test mc__uvm_enable_read_duplication mc__uvm_disable_read_duplication
    mc__uvm_set_preferred_location mc__uvm_unset_preferred_location mc__uvm_set_accessed_by
    mc__uvm_unset_accessed_by)
set(wrap_mc_ptr_index_test none)
set(wrap_mc_block_test mc__va_window_reserve mc__va_window_release mc__rm_alloc_device_block
    mc__rm_free_handle mc__uvm_map_buffer_range_at mc__uvm_free_range mc__va_window_back
    mc__va_window_unback mc__rm_alloc_os_descriptor_at mc__rm_alloc_sysmem_block_at mc__rm_unmap_memory
    mc__uvm_validate_va_range mc__uvm_disable_read_duplication mc__uvm_unset_accessed_by
    mc__uvm_unset_preferred_location mc__gpu_count mc__gpu_lookup)

# The cubin loader test reads mc_test_kernels.sm_86.cubin, which the loop above
# builds only when nvcc is found (MC_NVCC) and ampere_ga10x is in MC_ARCHS (sm_86
# is that backend's SM).  Without both, the test is skipped rather than failed.
if(NOT MC_NVCC OR NOT "ampere_ga10x" IN_LIST MC_ARCHS)
  set(skip_mc_module_test TRUE)
endif()

# mc_status_t's numbers against CUresult, from cuda.h.  Built only where cuda.h
# is installed (the nvcc search in cmake/LibmcKernels.cmake uses the same path);
# its absence is not an error.
find_path(MC_CUDA_INCLUDE_DIR cuda.h PATHS /usr/local/cuda/include)
if(MC_CUDA_INCLUDE_DIR)
  set(incs_mc_status_cuda_test "${MC_CUDA_INCLUDE_DIR}")
  set(srcs_mc_status_cuda_test "") # compiles against the headers only; it calls nothing
else()
  set(skip_mc_status_cuda_test TRUE)
endif()

# ld ignores --wrap of a symbol nothing references, so a wrapped mc__ function
# that was renamed would leave its test calling the real one.  Refuse that here.
set(lib_text "")
foreach(f IN LISTS MC_LIB_SRCS)
  file(READ "${f}" text)
  string(APPEND lib_text "${text}")
endforeach()

file(GLOB unit_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.c")
foreach(src IN LISTS unit_tests)
  get_filename_component(name "${src}" NAME_WE)
  if(skip_${name})
    continue()
  endif()
  set(srcs ${MC_LIB_SRCS})
  if(DEFINED srcs_${name})
    set(srcs ${srcs_${name}})
  endif()
  set(wrap ioctl)
  if(DEFINED wrap_${name})
    set(wrap ${wrap_${name}})
  endif()
  list(REMOVE_ITEM wrap none)
  # The name must still be defined: a type at the start of a line, then the name.
  # A mention in a comment or a call does not count.
  foreach(w IN LISTS wrap)
    if(w MATCHES "^mc__" AND NOT lib_text MATCHES "\n[A-Za-z][^;(\n]*[ *]${w}\\(")
      message(FATAL_ERROR "wrap_${name}: ${w} is not defined in the library sources")
    endif()
  endforeach()
  list(REMOVE_DUPLICATES srcs)
  add_executable(${name} "${src}" ${srcs})
  target_link_libraries(${name} PRIVATE mc_build_flags)
  if(DEFINED incs_${name})
    target_include_directories(${name} PRIVATE ${incs_${name}})
  endif()
  mc_set_compile_options(${name})
  list(TRANSFORM wrap PREPEND "LINKER:--wrap=")
  target_link_options(${name} PRIVATE ${wrap})
  add_test(NAME ${name} COMMAND ${name} ${args_${name}})
endforeach()
if(TARGET mc_module_test)
  target_compile_options(mc_module_test PRIVATE -fsanitize=address,undefined)
  target_link_options(mc_module_test PRIVATE -fsanitize=address,undefined)
  add_dependencies(mc_module_test mc-test-kernels)
endif()

# The lints: include layering, the style rules clang-format cannot express,
# public mc_ against internal mc__ names, names the documentation mentions, and
# the markers on values measured on one machine (each script's header says what
# it checks; measured-values also lists those values).
foreach(lint include-rules:includes style-rules:style name-rules:names doc-names:docnames
             measured-values:measured)
  string(REPLACE ":" ";" lint "${lint}")
  list(GET lint 0 name)
  list(GET lint 1 script)
  add_test(NAME ${name}
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" -P "${PROJECT_SOURCE_DIR}/cmake/${script}.cmake")
endforeach()

# The host gates.  check-conftest tests the probe generator against synthetic
# driver trees.  check-compat keeps the driver-release probes in mc/driver/.
# check-api-map holds mc/api.tsv's rules (every exported symbol names the
# libcuda functions it replaces).  check-abi holds the export contract: every
# export declared MC_API and in its map node.  check-link asserts libmc and every program resolve at exec time,
# which a successful link does not imply.
add_test(NAME check-api-map
  COMMAND bash "${PROJECT_SOURCE_DIR}/tools/test_api_map.sh" "${CMAKE_COMMAND}")
# check-hooks: this checkout runs tools/hooks/pre-commit, which refuses a
# commit whose exact tree tools/gate.sh did not pass.
add_test(NAME check-hooks COMMAND bash "${PROJECT_SOURCE_DIR}/tools/test_hooks.sh")
set_tests_properties(check-hooks PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME check-conftest
  COMMAND bash "${PROJECT_SOURCE_DIR}/tools/test_nvidia_conftest.sh" "${CMAKE_C_COMPILER}")
add_test(NAME check-compat
  COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
          -P "${PROJECT_SOURCE_DIR}/cmake/check_compat.cmake")
# Every public header but the experimental one, which is checked only when built.
file(GLOB abi_headers "${mc}/include/mc/*.h")
list(FILTER abi_headers EXCLUDE REGEX "mc_experimental\\.h$")
if(MC_ENABLE_EXPERIMENTAL)
  list(APPEND abi_headers ${mc}/include/mc/mc_experimental.h)
endif()
add_test(NAME check-abi
  COMMAND bash "${PROJECT_SOURCE_DIR}/tools/check_abi.sh" "$<TARGET_FILE:mc>" "${LIBMC_MAP}"
          ${abi_headers})
set(program_files "")
foreach(src IN LISTS programs)
  get_filename_component(name "${src}" NAME_WE)
  list(APPEND program_files "$<TARGET_FILE:${name}>")
endforeach()
add_test(NAME check-link
  COMMAND bash "${PROJECT_SOURCE_DIR}/tools/check_link.sh" "$<TARGET_FILE:mc>" ${program_files})
