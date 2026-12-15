#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
#
# test_hooks.sh — the check-hooks test: this checkout runs tools/hooks (so the
# pre-commit gate check cannot be missing), and the hook refuses every commit
# whose tree tools/gate.sh did not record.  Outside a git checkout (a release
# tarball) there is nothing to commit, and the test is skipped.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
if ! git -C "$root" rev-parse --git-dir >/dev/null 2>&1; then
    echo "SKIP: not a git checkout"
    exit 77
fi
fail=0
if [ "$(git -C "$root" config core.hooksPath || true)" != tools/hooks ]; then
    echo "FAIL: this checkout does not run tools/hooks: git config core.hooksPath tools/hooks"
    fail=1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
repo=$tmp/repo
git init -q "$repo"
mkdir -p "$repo/tools"
cp -r "$root/tools/hooks" "$root/tools/tree_id.sh" "$repo/tools/"
g() { git -C "$repo" -c user.name=t -c user.email=t@t -c commit.gpgsign=false -c core.hooksPath=tools/hooks "$@"; }
# A refusal counts only when it is the hook's.
refused() { ! g commit -q -m "$1" 2>"$tmp/err" && grep -q "gate.sh has not passed" "$tmp/err"; }
echo one >"$repo/a"
touch -d 2020-01-01 "$repo/a" # older than the index, so its entry is not racily clean
g add -A
if ! refused ungated; then
    echo "FAIL: a commit with no gate pass was accepted"
    fail=1
fi
stamp=$(git -C "$repo" rev-parse --absolute-git-dir)/gate-pass
echo "$(cd "$repo" && tools/tree_id.sh) quick now" >"$stamp"
if ! g commit -q -m gated; then
    echo "FAIL: a commit of the gated tree was refused"
    fail=1
fi
# An edit that keeps the size and the mtime (with ctime ignored, as within one
# second) reads as clean from stat data: the tree id must still see it.
git -C "$repo" config core.trustctime false
cp -p "$repo/a" "$tmp/ref"
echo two >"$repo/a"
touch -r "$tmp/ref" "$repo/a"
if [ "$(cd "$repo" && tools/tree_id.sh)" = "$(git -C "$repo" rev-parse 'HEAD^{tree}')" ]; then
    echo "FAIL: tree_id.sh missed an edit that kept the file's size and mtime"
    fail=1
fi
git -C "$repo" config --unset core.trustctime
touch "$repo/a"
echo new >"$repo/b"
echo "$(cd "$repo" && tools/tree_id.sh) quick now" >>"$stamp"
g add a
if ! refused partial; then
    echo "FAIL: a commit of part of the gated tree was accepted"
    fail=1
fi
g add b
if ! g commit -q -m whole; then
    echo "FAIL: a commit of the whole gated tree, untracked file included, was refused"
    fail=1
fi
# A commit that moves tests/parity/FAMILY needs the full gate's pass.
mkdir -p "$repo/tests/parity"
echo stream >"$repo/tests/parity/FAMILY"
g add -A
echo "$(cd "$repo" && tools/tree_id.sh) quick now" >>"$stamp"
if g commit -q -m family 2>"$tmp/err" || ! grep -q "run the full gate" "$tmp/err"; then
    echo "FAIL: a quick pass let a commit move tests/parity/FAMILY"
    fail=1
fi
echo "$(cd "$repo" && tools/tree_id.sh) full-without-drivers now" >>"$stamp"
if g commit -q -m family 2>"$tmp/err" || ! grep -q "run the full gate" "$tmp/err"; then
    echo "FAIL: a pass without check-drivers let a commit move tests/parity/FAMILY"
    fail=1
fi
echo "$(cd "$repo" && tools/tree_id.sh) full now" >>"$stamp"
if ! g commit -q -m family; then
    echo "FAIL: a full pass did not let a commit move tests/parity/FAMILY"
    fail=1
fi
# A rebase makes trees the gate never saw; verify_stamps.sh names them.
cp "$root/tools/verify_stamps.sh" "$repo/tools/"
first=$(git -C "$repo" rev-list --max-parents=0 HEAD)
if ! (cd "$repo" && tools/verify_stamps.sh "$first..HEAD" >/dev/null); then
    echo "FAIL: verify_stamps.sh refused commits that were all gated"
    fail=1
fi
echo three >"$repo/c"
g add -A
mkdir -p "$tmp/nohooks"
git -C "$repo" -c user.name=t -c user.email=t@t -c commit.gpgsign=false -c core.hooksPath="$tmp/nohooks" commit -q -m ungated
if (cd "$repo" && tools/verify_stamps.sh "$first..HEAD" >/dev/null 2>&1); then
    echo "FAIL: verify_stamps.sh passed a commit the gate never saw"
    fail=1
fi
# The record is the repository's: a tree gated in a linked worktree commits there.
git -C "$repo" worktree add -q --detach "$tmp/wt"
echo four >"$tmp/wt/d"
git -C "$tmp/wt" add -A
echo "$(cd "$tmp/wt" && tools/tree_id.sh) quick now" >>"$stamp"
if ! git -C "$tmp/wt" -c user.name=t -c user.email=t@t -c commit.gpgsign=false -c core.hooksPath=tools/hooks \
    commit -q -m linked 2>"$tmp/err"; then
    echo "FAIL: a tree gated in the repository's record was refused in a linked worktree: $(cat "$tmp/err")"
    fail=1
fi
[ "$fail" = 0 ] && echo "PASS: commits need a gate pass on their exact tree"
exit "$fail"
