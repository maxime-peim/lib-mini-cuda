# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by format-check and the include-rules test.
#   SOURCE_DIR  repository root
# Checks the layering in every #include:
#   - <mc/X> names a public header that exists (mc/include/mc/X), and a public
#     header includes only public headers and the driver's and the system's.
#   - "X" names an internal header as a path from one of the root directories the
#     including file may see (below), never relative to the including file.
#   - Internal headers are never included with angle brackets, public headers never
#     with quotes, and no include path contains "..".
#   - The driver layer (mc/driver/) wraps the RM and UVM ioctls and sits below the
#     rest of the library: it includes nothing from core/, hal/, arch/ or
#     experimental/.
# Each rule is "directory|root,root,...": files under the directory may include from
# those roots.  The library sees itself; the programs see their helpers; unit tests
# may also look inside the library.
set(rules
  "mc|mc"
  "tests/mc|tests/mc"
  "tests/unit|mc,tests/unit")
set(internal_roots mc tests/mc tests/unit)
set(below_driver "^(core|hal|arch|experimental)/")

include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")
mc_source_files(files)
mc_public_headers(public)

set(problems "")
foreach(file IN LISTS files)
  # The longest matching directory decides which roots the file may include from.
  set(allowed "")
  set(matched "")
  foreach(rule IN LISTS rules)
    string(REGEX MATCH "^[^|]*" dir "${rule}")
    string(LENGTH "${dir}" length)
    string(LENGTH "${matched}" best)
    if(file MATCHES "^${dir}/" AND length GREATER best)
      set(matched "${dir}")
      string(REGEX REPLACE "^[^|]*\\|" "" allowed "${rule}")
      string(REPLACE "," ";" allowed "${allowed}")
    endif()
  endforeach()
  if(NOT matched)
    list(APPEND problems "${file}: no include rule covers this directory")
    continue()
  endif()
  if(file MATCHES "^mc/include/")
    set(allowed "")
  endif()

  mc_read_lines("${SOURCE_DIR}/${file}" lines)
  set(number 0)
  foreach(line IN LISTS lines)
    math(EXPR number "${number} + 1")
    mc_decode_line(line)
    if(NOT line MATCHES "^[ \t]*#[ \t]*include[ \t]*([<\"])([^>\"]+)[>\"]")
      continue()
    endif()
    set(bracket "${CMAKE_MATCH_1}")
    set(path "${CMAKE_MATCH_2}")
    set(where "${file}:${number}")
    if(path MATCHES "\\.\\.")
      list(APPEND problems "${where}: \"..\" in include path ${path}")
    elseif(path MATCHES "^mc/")
      if(bracket STREQUAL "\"")
        list(APPEND problems "${where}: public header ${path} must be included as <${path}>")
      elseif(NOT path IN_LIST public)
        list(APPEND problems "${where}: no public header <${path}>")
      endif()
    elseif(bracket STREQUAL "\"")
      set(found FALSE)
      foreach(root IN LISTS allowed)
        if(EXISTS "${SOURCE_DIR}/${root}/${path}")
          set(found TRUE)
        endif()
      endforeach()
      if(NOT found)
        string(REPLACE ";" ", " roots "${allowed}")
        if(NOT roots)
          set(roots "none")
        endif()
        list(APPEND problems
          "${where}: \"${path}\" is not under a directory this file may include from (${roots})")
      elseif(file MATCHES "^mc/driver/" AND path MATCHES "${below_driver}")
        list(APPEND problems "${where}: the driver layer sits below ${path}")
      endif()
    else()
      foreach(root IN LISTS internal_roots)
        if(EXISTS "${SOURCE_DIR}/${root}/${path}")
          list(APPEND problems "${where}: internal header ${root}/${path} included with <>")
        endif()
      endforeach()
    endif()
  endforeach()
endforeach()

if(problems)
  list(JOIN problems "\n" report)
  message(FATAL_ERROR "include rules violated:\n${report}")
endif()
