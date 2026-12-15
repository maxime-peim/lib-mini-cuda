# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# A script run with -P gets no policies from the project; IN_LIST needs these.
cmake_minimum_required(VERSION 3.24)

# Script mode (cmake -P), run by format-check and the style-rules test.
#   SOURCE_DIR  repository root
# The style rules clang-format cannot express, in the C/CUDA sources:
#   - Comments are /* */ only: no // outside block comments and string literals.
#   - A trailing comment closes on its line; a longer one goes above the code.
#   - Trailing comments on consecutive lines start in the same column. clang-format
#     aligns them unless that would cross the column limit; then the long comment goes
#     on its own line above the code instead.
#   - A documented function declaration is its own paragraph: a top-level declaration
#     ending in ");" is followed by a blank line before the next comment.
#   - Every control statement's body takes braces, one line or not.
#   - A blank line follows a } alone on an indented line, which ends a block inside a
#     function, unless the next line closes a block too, is a case label or is a
#     preprocessor line. The format target adds it.
#   - At most three control statements nest in a function: an if, else, for, while, switch
#     or do indented four levels deep (16 columns, as clang-format lays it out) is one
#     too many.
#   - Each variable or member is declared on its own line: no "int a, b;".
#   - No assignment inside a control statement's condition, as in while ((c = f()) != EOF):
#     make the call, then test its result. A for loop's init and step may assign.
#   - A header's guard is its path from its include root behind an MC_ it does not
#     repeat: mc/context/context.h has MC_CONTEXT_CONTEXT_H, <mc/mcl.h> MC_MCL_H and
#     <mc/mc.h> MC_H.
#   - C files use the C23 spellings: nullptr, static_assert, thread_local, alignas,
#     alignof, bool without <stdbool.h>, [[gnu::...]] attributes and {} initializers.
#     The public headers (mc/include/mc/) stay C11 and C++, so they are exempt.
# And in every source, build and script file: an SPDX license header in the first lines.
include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")

set(problems "")

# SPDX headers, in the C/CUDA sources and the build, test and example files around them.
mc_source_files(files)
file(GLOB others RELATIVE "${SOURCE_DIR}"
  "${SOURCE_DIR}/CMakeLists.txt" "${SOURCE_DIR}/*/CMakeLists.txt"
  "${SOURCE_DIR}/cmake/*.cmake" "${SOURCE_DIR}/compat/*.cmake"
  "${SOURCE_DIR}/tools/*.sh" "${SOURCE_DIR}/tools/*.py")
foreach(file IN LISTS files others)
  file(STRINGS "${SOURCE_DIR}/${file}" head LIMIT_COUNT 5)
  if(NOT head MATCHES "SPDX-License-Identifier: MIT")
    list(APPEND problems "${file}:1: an SPDX-License-Identifier header must open the file")
  endif()
endforeach()

foreach(file IN LISTS files)
  # The guard a header must have, from its path.
  set(guard "")
  set(guard_seen FALSE)
  if(file MATCHES "\\.(h|cuh)$")
    # The path from the header's include root.  One match, not REGEX REPLACE, whose
    # ^ would match again after each replacement.
    string(REGEX MATCH "^(mc/include/mc|tests/mc|tests/parity/twins/include|tests/parity/twins/module|tests/unit|mc)/(.*)" guard "${file}")
    set(guard "${CMAKE_MATCH_2}")
    string(TOUPPER "${guard}" guard)
    string(REGEX REPLACE "[^A-Z0-9]" "_" guard "${guard}")
    if(NOT guard MATCHES "^MC_")
      set(guard "MC_${guard}")
    endif()
  endif()

  mc_read_lines("${SOURCE_DIR}/${file}" lines)
  set(number 0)
  set(in_block FALSE)
  set(previous "")
  set(statement "")  # First line of the current top-level statement.
  set(column "")     # Column of the trailing comment on the line above, if any.
  set(macro FALSE)   # Inside a #define continued with backslashes.
  set(header FALSE)  # Inside a control statement's header whose parentheses are open.
  set(depth 0)       # Open parentheses in that header.
  set(block_end FALSE) # The line above is a } that ends a block.
  foreach(line IN LISTS lines)
    math(EXPR number "${number} + 1")
    mc_decode_line(line)
    set(where "${file}:${number}")

    if(block_end AND NOT line STREQUAL "" AND NOT line MATCHES "^ *(}|#|case |default:)")
      list(APPEND problems "${where}: put a blank line after the } above, which ends a block (the format target adds it)")
    endif()
    set(block_end FALSE)
    if(line MATCHES "^ +}$")
      set(block_end TRUE)
    endif()

    if(guard AND NOT guard_seen AND line MATCHES "^#ifndef ([A-Za-z0-9_]+)")
      set(guard_seen TRUE)
      if(NOT CMAKE_MATCH_1 STREQUAL guard)
        list(APPEND problems "${where}: the header guard must be ${guard}")
      endif()
    endif()

    if(line MATCHES "^/\\*" AND previous MATCHES "\\);[ \t]*$" AND statement MATCHES "^[A-Za-z_]")
      list(APPEND problems "${where}: a blank line must separate this comment from the declaration above")
    endif()
    if(line MATCHES "^[^ \t]")
      set(statement "${line}")
    elseif(line STREQUAL "")
      set(statement "")
    endif()
    set(previous "${line}")

    # A trailing comment: code, then a comment that closes on this line.
    set(trailing "")
    if(NOT in_block AND line MATCHES "[^ \t].*/\\*.*\\*/[ \t]*$" AND NOT line MATCHES "^[ \t]*/\\*")
      string(FIND "${line}" "/*" trailing REVERSE)
    endif()
    if(NOT trailing STREQUAL "" AND NOT column STREQUAL "" AND NOT trailing EQUAL column)
      list(APPEND problems "${where}: align this trailing comment with the one above, or move the longer one above its line")
    endif()
    set(column "${trailing}")

    # bare is the code outside comments. Literals may hold comment markers: blank them out
    # first, characters before strings so '"' does not open a string.
    string(REGEX REPLACE "'([^'\\\\]|\\\\.)'" "''" code "${line}")
    string(REGEX REPLACE "\"([^\"\\\\]|\\\\.)*\"" "\"\"" code "${code}")
    set(bare "")
    while(TRUE)
      if(in_block)
        string(FIND "${code}" "*/" end)
        if(end EQUAL -1)
          break()
        endif()
        math(EXPR end "${end} + 2")
        string(SUBSTRING "${code}" ${end} -1 code)
        set(in_block FALSE)
      else()
        string(FIND "${code}" "/*" open)
        string(FIND "${code}" "//" slash)
        if(NOT slash EQUAL -1 AND (open EQUAL -1 OR slash LESS open))
          list(APPEND problems "${where}: use a /* */ comment, not //")
          string(SUBSTRING "${code}" 0 ${slash} code)
          string(APPEND bare "${code}")
          break()
        endif()
        if(open EQUAL -1)
          string(APPEND bare "${code}")
          break()
        endif()
        string(SUBSTRING "${code}" 0 ${open} before)
        string(APPEND bare "${before}")
        math(EXPR open "${open} + 2")
        string(SUBSTRING "${code}" ${open} -1 code)
        set(in_block TRUE)
        string(FIND "${code}" "*/" closes)
        if(bare MATCHES "[^ \t]" AND closes EQUAL -1)
          list(APPEND problems "${where}: a trailing comment must close on its line, so put a longer one above the code")
        endif()
      endif()
    endwhile()
    string(REGEX REPLACE "[ \t]+$" "" bare "${bare}")

    # C23 spellings, in C files: CUDA sources are C++, public headers C11 and C++.
    if(file MATCHES "\\.[ch]$" AND NOT file MATCHES "^mc/include/")
      set(w "[^A-Za-z0-9_]")
      if(bare MATCHES "(^|${w})NULL(${w}|$)")
        list(APPEND problems "${where}: write nullptr, not NULL")
      endif()
      if(bare MATCHES "(^|${w})(_Static_assert|_Thread_local|_Alignas|_Alignof|_Bool|_Noreturn)(${w}|$)")
        list(APPEND problems "${where}: ${CMAKE_MATCH_2} has a C23 keyword spelling")
      endif()
      if(bare MATCHES "#[ \t]*include[ \t]*<stdbool\\.h>")
        list(APPEND problems "${where}: bool is a C23 keyword: drop <stdbool.h>")
      endif()
      if(bare MATCHES "__attribute__")
        list(APPEND problems "${where}: write the attribute as [[gnu::...]]")
      endif()
      if(bare MATCHES "=[ \t]*{[ \t]*0[ \t]*}")
        list(APPEND problems "${where}: an empty initializer {} zeroes everything")
      endif()
    endif()

    # One declarator per declaration: a type, a name with an optional plain initializer,
    # then a comma and another bare name.  A wrapped parameter list has a type after its
    # comma, and a call's argument list a single word before it, so neither matches.
    set(declarator "[*]*[A-Za-z_][A-Za-z0-9_]*(\\[[^]]*\\])*")
    if(bare MATCHES "^[ \t]*((const|static|unsigned|signed|volatile|struct|enum|union) +)*[A-Za-z_][A-Za-z0-9_]*[ \t*]+${declarator}([ \t]*=[^,;(){}]*)?,[ \t]*${declarator}[ \t]*([=,;[]|$)"
       AND NOT bare MATCHES "^[ \t]*(return|case|goto|else|typedef) ")
      list(APPEND problems "${where}: declare each variable on its own line")
    endif()

    # Braces. Preprocessor lines and macro bodies are skipped.
    if(macro OR bare MATCHES "^[ \t]*#")
      set(macro FALSE)
      if(bare MATCHES "\\\\$")
        set(macro TRUE)
      endif()
      continue()
    endif()
    if(bare STREQUAL "")
      continue()
    endif()

    if(bare MATCHES "^(                )+ *(} )?(else|if|for|while|switch|do)( |\\(|{|$)")
      list(APPEND problems "${where}: more than three control statements nest here: write it flatter (STYLE.md, Layout)")
    endif()

    if(NOT header AND bare MATCHES "^[ \t]*(} )?(else )?(if|for|while) ?\\(")
      set(header TRUE)
      set(depth 0)
    elseif(NOT header AND bare MATCHES "^[ \t]*(} )?else( {)?$")
      set(header TRUE)
      set(depth 0)
    endif()
    if(header AND bare MATCHES "(\\(|; |&& |\\|\\| |!)\\([ \t]*[A-Za-z_][]A-Za-z0-9_.>[-]*[ \t]*([-+*/%&|^]|<<|>>)?=[^=]")
      list(APPEND problems "${where}: assign before the condition, then test the variable")
    endif()
    if(header)
      string(REGEX MATCHALL "\\(" opens "${bare}")
      string(REGEX MATCHALL "\\)" closes "${bare}")
      list(LENGTH opens opened)
      list(LENGTH closes closed)
      math(EXPR depth "${depth} + ${opened} - ${closed}")
      if(depth LESS_EQUAL 0)
        set(header FALSE)
        if(bare MATCHES "[)e]$")
          list(APPEND problems "${where}: a control statement's body takes braces, even one line")
        endif()
      endif()
    endif()
  endforeach()
endforeach()

if(problems)
  list(JOIN problems "\n" report)
  message(FATAL_ERROR "style rules violated:\n${report}")
endif()
