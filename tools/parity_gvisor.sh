#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright (c) 2026 The libmc authors
# SPDX-License-Identifier: MIT
# Run every parity twin in a gVisor sandbox with doorbell tracing, through
# libcuda-research's runner (harness/gvisor.py), so the GPU work each section
# submits sits beside libcuda's (`parity run --gvisor`).  Needs root through
# sudo and the nvproxy-doorbell runsc ($RUNSC).
#   tools/parity_gvisor.sh <build tree> <out dir> [research parity dir]
# Writes <out>/<family>/<probe>/{sentry.log,stdout.txt,stderr.txt} and
# <out>/status.tsv.
set -u
tree=$(realpath "$1") out=$(realpath -m "$2")
research=$(realpath "${3:-$(dirname "$0")/../../libcuda-research/reverse/parity}")
bin=$tree/bin/parity
mkdir -p "$out"
: > "$out/status.tsv"
cd "$research"
for exe in "$bin"/*/*; do
    p=${exe#"$bin"/}
    mkdir -p "$out/$p"
    start=$(date +%s)
    PYTHONPATH=. python3 -c '
import sys, pathlib
from harness import gvisor
out = pathlib.Path(sys.argv[2])
r = gvisor.run(pathlib.Path(sys.argv[1]), out, {})
(out / "stdout.txt").write_text(r.stdout)
(out / "stderr.txt").write_text(r.stderr)
sys.exit(r.returncode)' "$exe" "$out/$p" && st=ok || st=FAIL
    printf '%s\t%s\t%ss\n' "$p" "$st" "$(( $(date +%s) - start ))" | tee -a "$out/status.tsv"
done
