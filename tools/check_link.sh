#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
#
# check_link.sh LIB PROGRAM... — every built binary resolves its libraries at
# exec time.  A successful link does not imply it: binaries record libmc's
# SONAME as DT_NEEDED, so shipping the library under another filename links
# fine and then fails at exec with "cannot open shared object file", which a
# host without a GPU never exercises.
set -euo pipefail
lib=$1
shift
fail=0
undef=$(ldd -r "$lib" 2>&1 | grep "undefined symbol" || true)
if [[ -n "$undef" ]]; then
    echo "ERROR: $lib has undefined symbols:" >&2
    echo "$undef" >&2
    fail=1
fi
for b in "$@"; do
    missing=$(ldd -r "$b" 2>/dev/null | grep "not found" || true)
    if [[ -n "$missing" ]]; then
        echo "ERROR: $b has unresolved libraries:" >&2
        echo "$missing" >&2
        fail=1
    fi
done
[[ $fail -eq 0 ]] || exit 1
echo "  OK      link: $lib + $# binaries fully resolved"
