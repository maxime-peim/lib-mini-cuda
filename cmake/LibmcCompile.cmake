# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT

# Applies the project compile baseline to one of our own targets.
#
# C23 without GNU extensions plus POSIX.1-2008 is the platform contract: glibc
# then hides its extensions, so a non-POSIX call fails to compile.  The
# deliberate exceptions define _GNU_SOURCE themselves, before any include, and
# say why.  MC_WERROR lets packagers on newer compilers keep building when a
# new warning appears.
function(mc_set_compile_options target)
  target_compile_definitions(${target} PRIVATE _POSIX_C_SOURCE=200809L)
  set(flags -Wall -Wextra -Wpedantic -Wmissing-prototypes -Wstrict-prototypes)
  if(MC_WERROR)
    list(APPEND flags -Werror)
  endif()
  target_compile_options(${target} PRIVATE ${flags})
endfunction()
