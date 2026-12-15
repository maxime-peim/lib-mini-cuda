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
#   - The library's directories are layered (`layers` below): a file includes
#     headers only from its own directory or a lower one, except the listed
#     `upward` edges, which may only shrink.  context/'s sources rank above
#     every directory (see `layers`).
# Each rule is "directory|root,root,...": files under the directory may include from
# those roots.  The library sees itself; the programs see their helpers; the parity
# twins see their headers and kernels; unit tests may also look inside the library.
set(rules
  "mc|mc"
  "tests/mc|tests/mc"
  "tests/parity|tests/parity/twins/include,tests/parity/twins/module"
  "tests/unit|mc,tests/unit")
set(internal_roots mc tests/mc tests/parity/twins/include tests/unit)
# The library's directories in include order, lowest first: a file under mc/ may
# include a header from its own directory or one listed before it.  Each owns one
# level of libcuda's object model (mc/README.md, "Source layout").  The context
# ranks twice: what a context owns (its memory, channels, streams, modules)
# names it, so context/'s headers, which define it, sit just above gpu/; its
# sources create and destroy it and everything it owns, so they rank above every
# directory.  experimental/ holds the research paths, which plug into a context
# through its hooks (mc_ctx_ext_t), so it ranks above everything: it may include
# anything, and nothing else may include it.
set(layers base driver hal arch gpu context memory channel stream module)
set(i 0)
foreach(layer IN LISTS layers)
  set(rank_${layer} ${i})
  math(EXPR i "${i} + 1")
endforeach()
set(rank_context_sources ${i})
math(EXPR rank_experimental "${i} + 1")

# The includes that go up, as "file|header": none remain.  An entry would be a
# cycle to break, not a permission, and one nothing needs any more is an error.
set(upward "")
set(upward_used "")
string(REPLACE ";" " < " order "${layers}")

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
      elseif(file MATCHES "^mc/([^/]+)/")
        set(from "${CMAKE_MATCH_1}")
        string(REGEX MATCH "^[^/]+" to "${path}")
        if(DEFINED rank_${from})
          set(from_rank ${rank_${from}})
          if(from STREQUAL "context" AND file MATCHES "\\.c$")
            set(from_rank ${rank_context_sources})
          endif()
        endif()
        if(NOT DEFINED rank_${from} AND NOT from STREQUAL "include")
          list(APPEND problems "${where}: mc/${from}/ is not in the layer list (${order})")
        elseif(DEFINED rank_${from} AND DEFINED rank_${to} AND rank_${to} GREATER from_rank)
          if("${file}|${path}" IN_LIST upward)
            list(APPEND upward_used "${file}|${path}")
          else()
            list(APPEND problems "${where}: ${from}/ may not include ${to}/, a level above it (${order})")
          endif()
        endif()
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

foreach(edge IN LISTS upward)
  if(NOT edge IN_LIST upward_used)
    list(APPEND problems "${edge}: no longer included, so remove it from the upward list")
  endif()
endforeach()

if(problems)
  list(JOIN problems "\n" report)
  message(FATAL_ERROR "include rules violated:\n${report}")
endif()
