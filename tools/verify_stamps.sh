#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates
# SPDX-License-Identifier: MIT
#
# verify_stamps.sh [<range>] — every commit in <range> (default: what main does
# not have, main..HEAD) has a tree tools/gate.sh passed on (.git/gate-pass).
# tools/hooks/pre-commit holds each commit as it is made; a rebase or a
# cherry-pick makes new trees without running it, and this finds them.  Run it
# before a push or a merge; it names each commit to gate again.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
range=${1:-main..HEAD}
stamp=$(git rev-parse --path-format=absolute --git-common-dir)/gate-pass
missing=0
for commit in $(git rev-list --reverse "$range"); do
    tree=$(git rev-parse "$commit^{tree}")
    # A commit moving tests/parity/FAMILY closes a family: the full gate, as the hook asks.
    kind='[^ ]*'
    if git diff-tree --no-commit-id --name-only -r "$commit" | grep -qx 'tests/parity/FAMILY'; then
        kind='full'
    fi
    if ! { [ -f "$stamp" ] && grep -Eq "^$tree $kind " "$stamp"; }; then
        echo "not gated: $(git log -1 --format='%h %s' "$commit")"
        missing=$((missing + 1))
    fi
done
if [ "$missing" != 0 ]; then
    echo "$missing commit(s) in $range have a tree the gate never passed: check each one out and run tools/gate.sh" >&2
    exit 1
fi
echo "every commit in $range was gated"
