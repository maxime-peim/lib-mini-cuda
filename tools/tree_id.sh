#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
#
# tree_id.sh — the git tree id of the working tree as it stands: tracked files
# with their edits, and untracked files .gitignore does not exclude.  It is
# what `git write-tree` gives once everything is staged, so a commit of
# exactly this tree has this id.  tools/gate.sh records it when it passes and
# tools/hooks/pre-commit compares the commit's tree against it.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
# A fresh index of what is staged, with no stat data, so `add -A` reads every
# file: a copy of the real index would trust its stat data, and miss an edit
# that kept the size within the second the index was written.
GIT_INDEX_FILE=$dir/index git read-tree "$(git write-tree)"
GIT_INDEX_FILE=$dir/index git add -A
GIT_INDEX_FILE=$dir/index git write-tree
