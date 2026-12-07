# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by the format and format-check targets.
#   SOURCE_DIR    repository root
#   CLANG_FORMAT  the clang-format command, as a ';'-separated list (may be "uvx;clang-format")
#   CHECK         ON to report unformatted files and fail instead of rewriting them
# Files are listed when the target runs, not at configure time, so new files are
# never missed. Rewriting also puts a blank line after the } that ends a block, which
# clang-format cannot insert; style-rules checks it (cmake/style.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")
mc_source_files(files)
list(TRANSFORM files PREPEND "${SOURCE_DIR}/")
if(CHECK)
  set(mode --dry-run --Werror)
else()
  set(mode -i)
endif()
function(mc_clang_format)
  execute_process(COMMAND ${CLANG_FORMAT} ${mode} ${files} RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "clang-format failed")
  endif()
endfunction()

mc_clang_format()
if(CHECK)
  return()
endif()

# A } alone on an indented line ends a block inside a function. Unless the next line closes
# a block too, is a case label or is a preprocessor line, a blank line goes between them.
# Formatting again aligns trailing comments over the new blank lines.
set(changed FALSE)
foreach(file IN LISTS files)
  file(READ "${file}" text)
  string(REGEX REPLACE "\n( +)}\n( *[^ \n}#])" "\n\\1}\n\n\\2" fixed "${text}")
  string(REGEX REPLACE "\n( +)}\n\n( *)(case |default:)" "\n\\1}\n\\2\\3" fixed "${fixed}")
  if(NOT fixed STREQUAL text)
    file(WRITE "${file}" "${fixed}")
    set(changed TRUE)
  endif()
endforeach()
if(changed)
  mc_clang_format()
endif()
