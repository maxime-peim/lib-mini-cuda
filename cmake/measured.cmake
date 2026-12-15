# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by format-check and the measured-values test.
#   SOURCE_DIR  repository root
# A value libmc took from one machine (a libcuda capture, a board, a host)
# rather than from the driver's headers or from the system it runs on carries a
# marker that opens a line of the comment introducing it:
#   measured: <board> <driver release>; varies with <what it depends on>
# as in "/* measured: A2 615.71.09; varies with the board's FB size */".  Such a
# value may differ on another machine, so the markers are the list to re-measure
# on new hardware.  This check refuses a malformed marker and prints every
# marker, which is that list.
include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")

set(problems "")
set(inventory "")
set(marker "^(.*/\\*| *\\*)? *measured:")
set(form "measured: [A-Za-z0-9][A-Za-z0-9 ]* [0-9]+\\.[0-9]+\\.[0-9]+; varies with [^ ]")

mc_source_files(files)
foreach(file IN LISTS files)
  mc_read_lines("${SOURCE_DIR}/${file}" lines)
  set(number 0)
  foreach(line IN LISTS lines)
    math(EXPR number "${number} + 1")
    if(NOT line MATCHES "${marker}")
      continue()
    endif()

    mc_decode_line(line)
    if(line MATCHES "${form}")
      string(REGEX REPLACE "^.*measured: " "" text "${line}")
      string(REGEX REPLACE " *\\*/.*$" "" text "${text}")
      string(APPEND inventory "\n  ${file}:${number}: ${text}")
    else()
      list(APPEND problems "${file}:${number}: a measured: marker reads \"measured: <board> <release>; varies with <dependency>\"")
    endif()
  endforeach()
endforeach()

if(problems)
  list(JOIN problems "\n  " report)
  message(FATAL_ERROR "measured-value markers (cmake/measured.cmake):\n  ${report}")
endif()

message(STATUS "Values measured on one machine:${inventory}")
