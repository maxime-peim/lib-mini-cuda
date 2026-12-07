# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by the check-compat test.
#   SOURCE_DIR  repository root
# Driver-release probes (MC_NV_HAVE_*) are confined to the code that builds
# driver parameter structs, so a new release can never spread #if through the
# library.  Unit tests of those wrappers may mirror them.
file(GLOB_RECURSE files RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/mc/*.[ch]"
     "${SOURCE_DIR}/tests/*.[ch]")
list(FILTER files EXCLUDE REGEX "^(mc/driver|tests/unit)/")
set(bad "")
foreach(file IN LISTS files)
  file(READ "${SOURCE_DIR}/${file}" text)
  if(text MATCHES "MC_NV_HAVE_")
    list(APPEND bad "  ${file}")
  endif()
endforeach()
if(bad)
  list(JOIN bad "\n" report)
  message(FATAL_ERROR "MC_NV_HAVE_* belongs in mc/driver/ only; found in:\n${report}")
endif()
