# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by format-check and the name-rules test.
#   SOURCE_DIR  repository root
# The naming rules of STYLE.md, in the library (mc/, but for the device kernels):
#   - mc_ and mcl_ name only what the public headers (mc/include/mc/) declare. Every
#     other function another file of the library uses, static inline helpers in
#     internal headers included, is mc__<module>_<verb>, and the public headers
#     never mention mc__.
#   - A file-local function, inline or not, takes no prefix.
#   - A macro in an internal header starts with MC_.
#   - An mc__ function a source defines is declared in the header named after the
#     source: next to it, after its folder, or in mc/internal/.
include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")

set(problems "")

# Every mc_ and mcl_ word the public headers mention is public.
set(public "")
file(GLOB headers "${SOURCE_DIR}/mc/include/mc/*.h")
foreach(header IN LISTS headers)
  file(READ "${header}" text)
  string(REGEX MATCHALL "mcl?_[a-z0-9_]+" words "${text}")
  list(APPEND public ${words})
  if(text MATCHES "mc__")
    file(RELATIVE_PATH file "${SOURCE_DIR}" "${header}")
    list(APPEND problems "${file}: a public header must not mention mc__ names")
  endif()
endforeach()
list(REMOVE_DUPLICATES public)

mc_source_files(files)
list(FILTER files INCLUDE REGEX "^mc/.*\\.[ch]$")
list(FILTER files EXCLUDE REGEX "^mc/include/")
foreach(file IN LISTS files)
  set(header FALSE)
  if(file MATCHES "\\.h$")
    set(header TRUE)
  endif()

  mc_read_lines("${SOURCE_DIR}/${file}" lines)
  set(number 0)
  foreach(line IN LISTS lines)
    math(EXPR number "${number} + 1")
    mc_decode_line(line)
    set(where "${file}:${number}")

    if(header AND line MATCHES "^#define ([A-Za-z][A-Za-z0-9_]*)" AND NOT CMAKE_MATCH_1 MATCHES "^MC_")
      if(NOT CMAKE_MATCH_1 MATCHES "^mc__")
        list(APPEND problems "${where}: ${CMAKE_MATCH_1}: a macro in an internal header starts with MC_")
      endif()
    endif()

    # The function a top-level line declares or defines: the name before its first '('.
    set(name "")
    if(line MATCHES "^#define (mcl?_[a-z0-9_]*)\\(")
      set(name "${CMAKE_MATCH_1}")
    elseif(NOT line MATCHES "^(typedef|return|extern \"C\") " AND line MATCHES "^[A-Za-z][^(=]*[ *]([A-Za-z_][A-Za-z0-9_]*)\\(")
      set(name "${CMAKE_MATCH_1}")
    endif()
    if(NOT name OR name MATCHES "^(sizeof|offsetof|alignof|static_assert)$")
      continue()
    endif()

    if(line MATCHES "^static " AND NOT header)
      if(name MATCHES "^mcl?_")
        list(APPEND problems "${where}: the file-local ${name} takes no mc_ prefix")
      endif()
    elseif(name IN_LIST public)
      continue()
    elseif(NOT name MATCHES "^mc__")
      string(REGEX REPLACE "^(mc_)?" "mc__" internal "${name}")
      list(APPEND problems "${where}: ${name} is not in a public header: name it ${internal}")
    elseif(NOT header)
      # An internal function's prototype is in the header named after its source.
      get_filename_component(dir "${file}" DIRECTORY)
      get_filename_component(base "${file}" NAME_WE)
      get_filename_component(folder "${dir}" NAME)
      set(declared FALSE)
      foreach(candidate "${dir}/${base}.h" "${dir}/${folder}.h" "mc/internal/${base}.h")
        if(EXISTS "${SOURCE_DIR}/${candidate}")
          file(READ "${SOURCE_DIR}/${candidate}" text)
          string(FIND "${text}" "${name}(" at)
          if(at GREATER -1)
            set(declared TRUE)
          endif()
        endif()
      endforeach()
      if(NOT declared)
        list(APPEND problems
             "${where}: ${name} must be declared in ${dir}/${base}.h, ${dir}/${folder}.h or mc/internal/${base}.h")
      endif()
    endif()
  endforeach()
endforeach()

if(problems)
  list(JOIN problems "\n" report)
  message(FATAL_ERROR "Naming rules (STYLE.md):\n${report}")
endif()
