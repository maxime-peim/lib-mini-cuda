# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# Helpers for the script-mode checks (cmake -P) that read the C/CUDA sources.

# Every C/CUDA source and header under SOURCE_DIR, relative to it.  The SASS and
# cubin headers are generated (tools/gen_kernel_sass.sh, tools/gen_kernel_cubin.sh)
# and left as written.
function(mc_source_files out)
  file(GLOB_RECURSE files RELATIVE "${SOURCE_DIR}"
    "${SOURCE_DIR}/mc/*.[ch]" "${SOURCE_DIR}/mc/*.cu"
    "${SOURCE_DIR}/tests/*.[ch]")
  list(FILTER files EXCLUDE REGEX "_(sass|cubin)\\.h$")
  set(${out} "${files}" PARENT_SCOPE)
endfunction()

# libmc's public headers: mc/include/mc/*.h, included as <mc/X.h>.  Sets out to
# their include paths, such as mc/mcl.h.
function(mc_public_headers out)
  file(GLOB files RELATIVE "${SOURCE_DIR}/mc/include" "${SOURCE_DIR}/mc/include/mc/*.h")
  set(${out} "${files}" PARENT_SCOPE)
endfunction()

# The lines of a file as a list, empty lines included. A CMake list treats ';', '\' and an
# unbalanced '[' or ']' specially (file(STRINGS) would merge the lines after a "[0, n)"),
# so they are encoded; mc_decode_line restores a line.
function(mc_read_lines path out)
  file(READ "${path}" text)
  string(REPLACE "\\" "<bs>" text "${text}")
  string(REPLACE ";" "<sc>" text "${text}")
  string(REPLACE "[" "<lb>" text "${text}")
  string(REPLACE "]" "<rb>" text "${text}")
  string(REPLACE "\n" ";" text "${text}")
  set(${out} "${text}" PARENT_SCOPE)
endfunction()

macro(mc_decode_line var)
  string(REPLACE "<rb>" "]" ${var} "${${var}}")
  string(REPLACE "<lb>" "[" ${var} "${${var}}")
  string(REPLACE "<sc>" ";" ${var} "${${var}}")
  string(REPLACE "<bs>" "\\" ${var} "${${var}}")
endmacro()
