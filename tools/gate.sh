#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 The libmc authors
# SPDX-License-Identifier: MIT
#
# gate.sh [--quick] [--host-only] [--skip-drivers] [--gpu-only] — everything a change
# must pass before it lands, in one command, stopping at the first failure:
#
#   host     build, ctest (unit tests and lints), format-check; then the same
#            build and ctest without the experimental research paths
#            (the stable preset, MC_ENABLE_EXPERIMENTAL=OFF)
#   drivers  check-drivers: the host gates against every verified release
#   GPU      the build for the loaded driver release, the integration
#            matrix (tools/run_mc_tests.py), and the parity twins
#            (tools/parity.py check): each libcuda-research probe rewritten
#            against libmc, its driver calls held to the recorded baseline and
#            its results to what the cards in tests/parity allow; then the
#            matrix and the twins again on that release's stable build, the
#            library as shipped
#
# --quick is the gate for each commit: the default build's host step and its
# GPU matrix and twins, without check-drivers or the stable build.  The full
# gate runs once a family is finished, before its review.  Each step prints
# how long it took.
#
# A full or quick pass records the working tree's id (tools/tree_id.sh) in
# .git/gate-pass, which every worktree of the repository shares (a tree id
# names its content, wherever it was gated), if the tree did not change while the gate ran, other than
# the verification record parity.py check writes for the loaded board's set;
# tools/hooks/pre-commit refuses a commit of any other tree.  --host-only and
# --gpu-only run part of the gate and record nothing.
#
# --gpu-only runs only the GPU step, for a machine whose GPU is the point
# (an H100 rented by the hour) after the host steps passed on another: they
# never touch a GPU, so their result does not depend on the machine.  The
# Python demo cell still needs a default build's bindings (build/python).
#
# The twins' host checks (the decoder and card rules, LEDGER.md, the twin lint
# and the clang analyzer) run with ctest, in the host step.
#
# Environment:
#   CUDA_VISIBLE_DEVICES, CUDA_DEVICE_ORDER  as for libcuda; the parity twins
#                     that test another GPU need two visible.  CUDA_DEVICE_ORDER
#                     defaults to PCI_BUS_ID.
set -euo pipefail

host_only=0 drivers=1 host=1 stable=1
for arg in "$@"; do
    case $arg in
    --quick) drivers=0 stable=0 ;;
    --host-only) host_only=1 ;;
    --skip-drivers) drivers=0 ;;
    --gpu-only) host=0 drivers=0 ;;
    *)
        echo "usage: $0 [--quick] [--host-only] [--skip-drivers] [--gpu-only]" >&2
        exit 2
        ;;
    esac
done

root=$(cd "$(dirname "$0")/.." && pwd)
export CUDA_DEVICE_ORDER=${CUDA_DEVICE_ORDER:-PCI_BUS_ID}

last=$SECONDS
step() {
    printf '\n(%ds)\n== %s\n' $((SECONDS - last)) "$*"
    last=$SECONDS
}

cd "$root"
tree_id=$(tools/tree_id.sh)
# The gate passed on the tree it started on: record it for tools/hooks/pre-commit.
passed() {
    if [ "$host" = 0 ]; then
        return
    fi
    now=$(tools/tree_id.sh)
    # parity.py check writes a set's verified.json when every twin passes; any other change
    # while the gate ran voids the run.
    if [ "$now" != "$tree_id" ]; then
        if git diff-tree -r --name-only "$tree_id" "$now" |
            grep -v '^tests/parity/baselines/[^/]*/verified\.json$' >/dev/null; then
            echo "the tree changed while the gate ran: nothing recorded, run it again" >&2
            exit 1
        fi
        echo "the twins' verification record changed: stage it (git add tests/parity/baselines)"
        tree_id=$now
    fi
    stamp=$(git rev-parse --path-format=absolute --git-common-dir)/gate-pass
    gpus=$(nvidia-smi --query-gpu=name --format=csv,noheader 2>/dev/null | tr ' \n' '_,' | sed 's/,$//')
    { cat "$stamp" 2>/dev/null || true
        echo "$tree_id $1 $(date -u +%FT%TZ) gpus=${gpus:-none} visible=${CUDA_VISIBLE_DEVICES:-unset}"
    } >"$stamp.tmp"
    mv "$stamp.tmp" "$stamp"
}

if [ "$host" = 1 ]; then
    step host
    [ -f build/CMakeCache.txt ] || cmake --preset default
    cmake --build build
    ctest --preset default
    # Without uv the tools' own tests are never registered, and ctest passes without them.
    for t in parity-status parity-ledger python-parity docs-lint; do
        ctest --preset default -N -R "^$t\$" | grep -q "Total Tests: 1" ||
            { echo "ctest has no $t test (is uv installed?): the gate needs it" >&2; exit 1; }
    done
    cmake --build build --target format-check
    # The catalog and the baselines are libcuda-research's own at the commit the catalog pins (a
    # checkout beside this one, or $LIBCUDA_RESEARCH); every gate requires one.
    python3 tools/parity.py research --require
    if [ "$stable" = 1 ]; then
        [ -f build-stable/CMakeCache.txt ] || cmake --preset stable
        cmake --build build-stable
        ctest --preset stable
    fi
fi

if [ "$drivers" = 1 ]; then
    step "drivers (every verified release)"
    cmake --build build --target check-drivers
fi

if [ "$host_only" = 1 ]; then
    step "host gates passed"
    exit 0
fi

release=$(cat /sys/module/nvidia/version)
tree=build/drivers/$release
step "GPU: driver $release"
[ -f "$tree/CMakeCache.txt" ] || cmake -B "$tree" -DNVIDIA_SRC="third_party/nvidia/$release"
cmake --build "$tree"
python3 tools/run_mc_tests.py --bin-dir "$tree/bin"

step parity
python3 tools/parity.py check --no-skips --build "$tree"
# STATUS.md is computed from the verification record check just wrote: a stale one
# here would be a stamped tree whose own ctest fails.
python3 tools/parity.py status --check

if [ "$stable" = 1 ]; then
    stable_tree=$tree-stable
    step "GPU: driver $release, stable build"
    [ -f "$stable_tree/CMakeCache.txt" ] ||
        cmake -B "$stable_tree" -DNVIDIA_SRC="third_party/nvidia/$release" -DMC_ENABLE_EXPERIMENTAL=OFF
    cmake --build "$stable_tree"
    python3 tools/run_mc_tests.py --bin-dir "$stable_tree/bin"
    step "parity, stable build"
    python3 tools/parity.py check --no-skips --build "$stable_tree"
    python3 tools/parity.py status --check
    passed "$([ "$drivers" = 1 ] && echo full || echo full-without-drivers)"
    step "gate passed"
else
    passed quick
    step "quick gate passed"
fi
