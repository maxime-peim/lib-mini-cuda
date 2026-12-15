# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by format-check and the doc-names test.
#   SOURCE_DIR  repository root
# Every mc_, mc__, mcl_, MC_ or MCL_ name the documentation mentions exists in the sources, and
# so does every upper-case name with an underscore inside a code span (`MC_NV_HAVE_`),
# so a rename cannot leave the docs behind. A name ending in "_" (`MC_FEAT_*`) only
# needs an identifier that starts with it, and one ending in digits only needs its
# stem, which a macro pastes the number onto.
include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")

mc_source_files(files)
file(GLOB build_files RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/cmake/*.cmake"
     "${SOURCE_DIR}/compat/*.cmake" "${SOURCE_DIR}/CMakeLists.txt" "${SOURCE_DIR}/*/CMakeLists.txt"
     "${SOURCE_DIR}/tools/*.sh" "${SOURCE_DIR}/tools/*.py" "${SOURCE_DIR}/CMakePresets.json" "${SOURCE_DIR}/mc/libmc.map.in" "${SOURCE_DIR}/mc/api.tsv"
     "${SOURCE_DIR}/mc/experimental/kernels/*.cu" "${SOURCE_DIR}/mc/experimental/arch/*/*_sass.h"
     "${SOURCE_DIR}/mc/arch/*/*_cubin.h")
list(FILTER build_files EXCLUDE REGEX "^cmake/docnames\\.cmake$")
set(sources "")
foreach(file IN LISTS files build_files)
  file(READ "${SOURCE_DIR}/${file}" text)
  string(APPEND sources "${text}\n")
endforeach()
string(REGEX MATCHALL "[mM][cC][lL]?_[A-Za-z0-9_]*" known "${sources}")
string(REGEX MATCHALL "[A-Z][A-Z0-9]*_[A-Z0-9_]*" capitals "${sources}")
list(APPEND known ${capitals})
list(REMOVE_DUPLICATES known)

file(GLOB docs RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/*.md" "${SOURCE_DIR}/mc/README.md"
     "${SOURCE_DIR}/docs/*.md")

set(problems "")
foreach(doc IN LISTS docs)
  mc_read_lines("${SOURCE_DIR}/${doc}" lines)
  set(number 0)
  foreach(line IN LISTS lines)
    math(EXPR number "${number} + 1")
    mc_decode_line(line)
    # Links to other documents, such as docs/mc_architecture.md, name files.
    string(REGEX REPLACE "[A-Za-z0-9_/.-]+\\.md" "" line "${line}")
    string(REGEX MATCHALL "(mcl?__?[a-z0-9_]+|MCL?_[A-Z0-9_]+)" names "${line}")
    # Upper-case names in code spans. Of -DNAME options only ours, MC_*, are checked;
    # the rest are CMake's.
    string(REGEX MATCHALL "`[^`]+`|<code>[^<]*</code>" spans "${line}")
    foreach(span IN LISTS spans)
      string(REGEX REPLACE "-D(MC_)" " \\1" span "${span}")
      string(REGEX REPLACE "-D[A-Z][A-Z0-9_]*" "" span "${span}")
      string(REGEX MATCHALL "(^|[^A-Za-z0-9_])[A-Z][A-Z0-9]*_[A-Z0-9_]*[a-z]?" found "${span}")
      foreach(match IN LISTS found)
        string(REGEX REPLACE "^[^A-Z]" "" match "${match}")
        # A mixed-case word such as CAS_acq is prose, not a name.
        if(NOT match MATCHES "[a-z]$")
          list(APPEND names "${match}")
        endif()
      endforeach()
    endforeach()
    list(REMOVE_DUPLICATES names)
    foreach(name IN LISTS names)
      if(name IN_LIST known)
        continue()
      endif()
      if(name MATCHES "_$")
        string(FIND "${sources}" "${name}" at)
        if(at GREATER -1)
          continue()
        endif()
      elseif(name MATCHES "^(.*[a-z_])[0-9]+$" AND CMAKE_MATCH_1 IN_LIST known)
        continue()
      endif()
      list(APPEND problems "${doc}:${number}: ${name} names nothing in the sources")
    endforeach()
  endforeach()
endforeach()

if(problems)
  list(JOIN problems "\n" report)
  message(FATAL_ERROR "Documentation names (cmake/docnames.cmake):\n${report}")
endif()
