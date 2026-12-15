#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
#
# test_api_map.sh — the check-api-map test: cmake/LibmcApi.cmake writes the
# version script from mc/api.tsv, and refuses every table that would export a
# symbol without naming the libcuda functions it replaces.
#
#   tools/test_api_map.sh <cmake>

set -euo pipefail
cmake=$1
root=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail=0

run() { "$cmake" -DTABLE="$1" -DTEMPLATE="$2" -DOUT="$tmp/out.map" -P "$root/cmake/LibmcApi.cmake"; }

if ! run "$root/mc/api.tsv" "$root/mc/libmc.map.in" >"$tmp/log" 2>&1; then
    echo "FAIL: the real table is refused:" && cat "$tmp/log"
    fail=1
fi

printf 'A {\n  global:\n@SYMBOLS:MC_1.0@\n};\nX {\n  global:\n@SYMBOLS:MC_EXPERIMENTAL@\n};\nR {\n  global:\n@SYMBOLS:MCL@\n};\n' >"$tmp/t.in"
good=$'mc_a\tMC_1.0\tcuMemAlloc, cuMemFree\nmc_x\tMC_EXPERIMENTAL\texperimental\nmcl_r\tMCL\tnone: raw'
printf '%s\n' "$good" >"$tmp/good.tsv"
if ! run "$tmp/good.tsv" "$tmp/t.in" >"$tmp/log" 2>&1 || ! grep -q '^    mc_a;$' "$tmp/out.map"; then
    echo "FAIL: a well-formed table is refused or misplaced:" && cat "$tmp/log"
    fail=1
fi

refuse() {
    printf '%s\n' "$2" >"$tmp/bad.tsv"
    if run "$tmp/bad.tsv" "$tmp/t.in" >"$tmp/log" 2>&1; then
        echo "FAIL: accepted $1"
        fail=1
    fi
}
x=$'mc_x\tMC_EXPERIMENTAL\texperimental\nmcl_r\tMCL\tnone: raw'
refuse "an empty libcuda column" $'mc_a\tMC_1.0\t\n'"$x"
refuse "a libcuda column naming no function" $'mc_a\tMC_1.0\tmemory\n'"$x"
refuse "a bare none" $'mc_a\tMC_1.0\tnone:\n'"$x"
refuse "a stable symbol marked experimental" $'mc_a\tMC_1.0\texperimental\n'"$x"
refuse "an experimental symbol naming libcuda" $'mc_a\tMC_1.0\tcuMemAlloc\nmc_x\tMC_EXPERIMENTAL\tcuMemAlloc\nmcl_r\tMCL\tnone: raw'
refuse "a raw-tier symbol naming libcuda" $'mc_a\tMC_1.0\tcuMemAlloc\nmc_x\tMC_EXPERIMENTAL\texperimental\nmcl_r\tMCL\tcuMemAlloc'
refuse "a symbol listed twice" "$good"$'\nmc_a\tMC_1.0\tcuMemAlloc'
refuse "a node missing from the template" "$good"$'\nmc_b\tMC_1.1\tcuMemAlloc'
refuse "a template node with no symbol" $'mc_a\tMC_1.0\tcuMemAlloc\nmcl_r\tMCL\tnone: raw'
refuse "a row that is not three columns" "$good"$'\nmc_b MC_1.0 cuMemAlloc'

[ "$fail" = 0 ] && echo "PASS: api.tsv writes the version script and refuses unmapped symbols"
exit "$fail"
