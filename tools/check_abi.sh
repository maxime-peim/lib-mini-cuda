#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 The libmc authors
# SPDX-License-Identifier: MIT
#
# check_abi.sh LIB MAP HEADER... — the export contract, checked from the
# outside.  Every symbol LIB exports, whatever its name, must be declared
# MC_API in one of the HEADERs and sit in the version node MAP assigns it;
# every such declaration must be exported.  Compared as name@@node pairs, so
# a stray internal export, a missing MC_API and a symbol in the wrong node
# all show up as a diff line.
set -euo pipefail
export LC_ALL=C # one collation for sort, comm and diff

lib=$1 map=$2
shift 2
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# Exported: "name@@node", skipping the version-definition symbols (type A).
nm -D --defined-only "$lib" | awk '$2 != "A" { print $3 }' | sort -u \
    > "$tmp/actual"

# Declared: every MC_API function name in the headers given.
grep -h '^MC_API' "$@" | sed -E 's/.*[ *]([a-z_][a-z0-9_]*)\(.*/\1/' \
    | sort -u > "$tmp/declared"

# Assigned: "name@@node" for each global the map lists, restricted to the
# declared names (the map also lists experimental symbols a stable build
# does not define).
awk '
    /^[A-Za-z_][A-Za-z0-9_.]* *\{/ { node = $1 }
    /^[ \t]+local:/                 { node = "" }
    node != "" && /^[ \t]+[a-z_][a-z0-9_]*;[ \t]*$/ {
        gsub(/[ \t;]/, ""); print $0 "@@" node
    }' "$map" | sort -u > "$tmp/assigned"
awk -F'@@' 'NR == FNR { want[$1] = 1; next } want[$1]' \
    "$tmp/declared" "$tmp/assigned" > "$tmp/expected"

# A declared name the map never assigns would vanish from both sides.
missing=$(awk -F'@@' '{ print $1 }' "$tmp/expected" | sort -u \
          | comm -13 - "$tmp/declared")
if [ -n "$missing" ]; then
    echo "ERROR: declared MC_API but not in $map:" >&2
    echo "$missing" >&2
    exit 1
fi
if ! diff -u "$tmp/expected" "$tmp/actual" >&2; then
    echo "ERROR: exports (+) differ from the headers' MC_API set in the" \
         "map's nodes (-)." >&2
    exit 1
fi
echo "  OK      ABI: $(wc -l < "$tmp/actual") exported symbols, each declared" \
     "and in its node"
