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
foreach(src IN LISTS programs)
  get_filename_component(name "${src}" NAME_WE)
  add_executable(${name} "${src}" ${helpers})
  target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/mc" ${MC_SDK_INCLUDES})
  target_compile_definitions(${name} PRIVATE
    MC_ENABLE_EXPERIMENTAL=$<BOOL:${MC_ENABLE_EXPERIMENTAL}>)
  mc_set_compile_options(${name})
  target_link_libraries(${name} PRIVATE mc)
  add_dependencies(mc-all ${name})
endforeach()

# Unit tests.  Each links the library sources it needs directly, not the .so,
# and interposes libc entry points with --wrap, so the suite runs without a GPU,
# root or /dev/nvidia*.  Adding tests/unit/foo.c is enough to get it built and
# run; a test that needs other sources or wraps says so below.  "none" wraps
# nothing: a test that links driver code but never calls into it still needs
# --wrap suppressed, or the linker demands a __wrap_ioctl it has no reason to
# define.
set(rm_srcs ${mc}/driver/log.c ${mc}/driver/rm.c ${mc}/driver/uvm.c ${mc}/driver/mcl.c)
# Every backend the build enables, plus what their descriptors reach into, so
# adding a backend does not mean editing the tests that touch the registry.
set(backend_srcs ${MC_ARCH_SRCS} ${rm_srcs})

set(srcs_mc_rm_version_test ${rm_srcs})
set(srcs_mc_lce_selection_test ${mc}/core/engine.c ${rm_srcs})
set(wrap_mc_init_version_test open ioctl close)
set(srcs_mc_channel_alloc_params_test ${rm_srcs})
set(srcs_mcl_test ${rm_srcs})
set(wrap_mcl_test ioctl open close)
set(wrap_mc_methods_test none)
set(srcs_mc_methods_test ${mc}/hal/methods.c ${backend_srcs})
set(wrap_mc_feature_test none)
set(srcs_mc_feature_test ${mc}/core/feature.c ${rm_srcs})
set(wrap_mc_arch_desc_test none)
set(srcs_mc_arch_desc_test ${backend_srcs} ${mc}/hal/registry.c)
set(srcs_mc_arch_detect_test ${mc}/hal/detect.c ${mc}/hal/registry.c ${backend_srcs})
set(wrap_mc_qmd_test none)
set(srcs_mc_qmd_test ${mc}/arch/ampere/qmd_v03.c ${mc}/arch/hopper/qmd_v04.c)
set(wrap_mc_userd_addr_test none)
set(srcs_mc_userd_addr_test ${backend_srcs} ${mc}/hal/registry.c)
# Plain mmap bookkeeping: links the library but issues no ioctl.
set(wrap_mc_va_pool_test none)

file(GLOB unit_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.c")
foreach(src IN LISTS unit_tests)
  get_filename_component(name "${src}" NAME_WE)
  set(srcs ${MC_LIB_SRCS})
  if(DEFINED srcs_${name})
    set(srcs ${srcs_${name}})
  endif()
  set(wrap ioctl)
  if(DEFINED wrap_${name})
    set(wrap ${wrap_${name}})
  endif()
  list(REMOVE_ITEM wrap none)
  list(REMOVE_DUPLICATES srcs)
  add_executable(${name} "${src}" ${srcs})
  target_link_libraries(${name} PRIVATE mc_build_flags)
  mc_set_compile_options(${name})
  list(TRANSFORM wrap PREPEND "LINKER:--wrap=")
  target_link_options(${name} PRIVATE ${wrap})
  add_test(NAME ${name} COMMAND ${name})
endforeach()

# The lints: include layering, the style rules clang-format cannot express,
# public mc_ against internal mc__ names, and names the documentation mentions
# (each script's header says what it checks).
foreach(lint include-rules:includes style-rules:style name-rules:names doc-names:docnames)
  string(REPLACE ":" ";" lint "${lint}")
  list(GET lint 0 name)
  list(GET lint 1 script)
  add_test(NAME ${name}
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" -P "${PROJECT_SOURCE_DIR}/cmake/${script}.cmake")
endforeach()

# The host gates.  check-conftest tests the probe generator against synthetic
# driver trees.  check-compat keeps the driver-release probes in mc/driver/.
# check-abi holds the export contract: every export declared MC_API and in its
# map node.  check-link asserts libmc and every program resolve at exec time,
# which a successful link does not imply.
add_test(NAME check-conftest
  COMMAND bash "${PROJECT_SOURCE_DIR}/tools/test_nvidia_conftest.sh" "${CMAKE_C_COMPILER}")
add_test(NAME check-compat
  COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
          -P "${PROJECT_SOURCE_DIR}/cmake/check_compat.cmake")
set(abi_headers ${mc}/include/mc/mc.h ${mc}/include/mc/mc_interop.h ${mc}/include/mc/mcl.h)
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
