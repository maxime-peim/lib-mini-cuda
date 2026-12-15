#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""parity — hold libmc's parity twins to what libcuda does.

    tools/parity.py check --build <build tree> [--baseline <set>] [<family> ...] [--record]
    tools/parity.py ledger [--check]
    tools/parity.py status [--check]

Each twin, tests/parity/twins/<family>/<probe>.c, is a libcuda-research probe
rewritten against libmc.  What libcuda did in that probe on a board is
tests/parity/baselines/<board>-<driver>/<family>/<probe>.libcuda, exported
once by libcuda-research (`parity export`): the driver calls of each section
and the results the probe printed.  It is data: nothing here reads
libcuda-research.

`check` picks the baseline set whose exports name the loaded GPU and driver
(every visible GPU must be that board), and fails, naming the gap, when no
set does: export the probes on that board first.  --baseline names a set
instead.  It then runs each twin on the GPU with the tracer (tests/parity/twins/tracer.c),
reduces its trace to the same lines (tools/parity_trace.py), and fails when:
  - a section whose calls matched libcuda's (not listed for its probe in
    the baseline set's regress.json) no longer does; one that now matches is reported, and
    --record writes the new baseline;
  - a result of a probe a parity card answers for differs and no card entry
    explains it, or an entry's `expects` does not hold, or an entry no longer
    differs.  A probe no parity card answers for has only its calls checked.

The cards, tests/parity/cards/<family>/<function>.md, list the known differences in
their `## Differences` section and what libmc does past libcuda in their
`## Beyond libcuda` section; LEDGER.md gathers both.  The entry format is the
one libcuda-research's ledger used before the comparison moved here:

    - intended `<label prefix>` expects `<libmc's result>`: why.
    - gap `<label prefix>`: what libmc does not do yet.
    - timing `<label>` [expects `<v> | <v>`]: why the run decides it.
    - quirk: libcuda's own odd behaviour.

A timing entry names one section, never a prefix, and excuses a differing
result only when `expects` lists every value it may take; STATUS lists it as
a caveat.  In every section an intended or timing entry excuses, libmc's own
calls are pinned in baselines/<set>/excused.json (`check --record` writes
them; a timing section keeps each variant): a change there fails `check`.  A
section of the probe the twin never ran fails `check` whatever the cards say.

Every card has a `## Beyond libcuda` section: prose starting "None" (no
entries), or entries:

    - done `<test>`: what libmc does that libcuda does not.
    - done `<test>` on <set>, ...: the same, measured on those sets only.
    - idea: what libmc could do, not done.

A done entry's test is a unit test, `tests/unit/<file>.c:<function>` defined
there, or a section or result label of the card's probes: the whole label, or
a prefix ending in `/`, present in every baseline set with an export of the
card's probes (or in each set the entry names).  `ledger` fails otherwise.

`status` gives every libcuda function one status, computed, never written by
hand, into STATUS.md:

    missing   no exported libmc symbol names it in mc/api.tsv;
    undeclared  not implemented, and no cuda.h header declares it (the
              catalog marks it): no signature to build against, so not a
              target until a header declares it;
    partial   named, but blocked: a contract claim no probe measures; a
              probed label libmc does not compare (its probe has no twin, no
              export holding the label on a board it is exported on, no
              recorded baseline there, or no status: parity card covering
              it); a libmc card not at status: parity; a section whose calls
              differ with no `intended` or `timing` entry; a `gap`; or a
              family not yet strict (its probed marks judged rather than
              checked against printed results; libcuda-research's
              cards/STRICT); or an export whose capture ran another
              probe source than the catalog describes (the header's
              `source <hash>`, a content hash of the probe and the files
              it includes, against the catalog's `probes`).  A claim
              marked unreachable, n/a, untriggered (a return code no tried
              input produces), or waiting on a later family is
              listed, not a blocker; once tests/parity/FAMILY moves past
              the family a claim waits on, status fails until it is
              measured or restated;
              A probe must be exported on every baseline set, or its set's
              EXEMPT file names it with the reason (a second GPU the board
              lacks); each status shows the sets its card's probes are
              compared on, and how many of its claims are measured;
              A board the card's probes are compared on must hold a
              verified.json matching the current inputs (libmc's sources,
              twins, cards, that set's baselines): `check` writes it when
              every twin passes there, unfiltered and nothing skipped;
    on par    named and nothing blocks it;
    exceeds   on par, and a `done` entry is for it (names it, or its label
              starts with it; any on a single-function card).
A mapped function no twin calls the mapped libmc symbol of is blocked too:
its comparison exercised another symbol.

What libcuda's functions are, and each card's contract claims, come from
tests/parity/catalog.json, exported by libcuda-research (`parity catalog
--export`); a name in mc/api.tsv that is not in it fails.  libmc pins research
by commit: the catalog names the research commit it was exported at, and
`research` holds the catalog and every baseline to research at that commit, not
to its working tree, so research can move without breaking a gate.  `pin`
adopts a newer research commit: it re-exports the catalog there and copies
the baselines libmc holds (and each `--adopt`ed new one) at that commit.

An entry holds on every board unless it names its baseline sets after the
section and `expects`: `- intended `<prefix>` expects `<v>` on a2-615.71.09: why`.
A twin the build did not make (the module twins need nvcc) is skipped, with a
notice.  A probe with no recorded baseline on the set fails `check` until
`check --record` records it.
"""

from __future__ import annotations

import argparse
import difflib
import functools
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import parity_trace  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
PARITY = ROOT / "tests/parity"
CARDS = PARITY / "cards"
BASELINES = PARITY / "baselines"
LEDGER = PARITY / "LEDGER.md"
STATUS = PARITY / "STATUS.md"
CATALOG = PARITY / "catalog.json"
TWINS = PARITY / "twins"
API = ROOT / "mc/api.tsv"
# The families in the order they are brought to parity (by dependency), and the one in progress.
FAMILY_ORDER = ("init", "memory", "stream", "copy", "module", "vmm", "interop", "graph")
FAMILY = PARITY / "FAMILY"

KINDS = ("intended", "gap", "timing", "quirk")
EXCUSES = ("intended", "gap", "timing")
_ENTRY = re.compile(r"^- (?P<kind>\w+)(?: `(?P<section>[^`]+)`)?(?: expects `(?P<expects>[^`]+)`)?"
                    r"(?: on (?P<boards>[a-z0-9.\-]+(?:, [a-z0-9.\-]+)*))?(?: \(waits: (?P<waits>\w+)\))?:(?: (?P<text>.*))?$")
_BEYOND = re.compile(r"^- (?:done `(?P<ref>[^`]+)`(?: on (?P<boards>[a-z0-9.\-]+(?:, [a-z0-9.\-]+)*))?|idea): (?P<text>\S.*)$")
_NONE = re.compile(r"^None(?:[.:]| |$)")
_UNIT_REF = re.compile(r"^(?P<file>tests/[\w/.\-]+\.c):(?P<fn>\w+)$")
_HEADER = re.compile(r"^# \S+ cuda: (?P<gpu>[^,]+), driver (?P<driver>[^,]+),")

Results = dict[str, list[str]]
Pairs = dict[str, tuple[list[str], list[str]]]


# ── libcuda's side and the twin's ─────────────────────────────────────────────


@dataclass
class Libcuda:
    sections: dict[str, list[str]]  # label -> lines, in libcuda's order
    results: Results


def parse_results(text: str) -> Results:
    """`= <label>: <value>` lines, by label, in order."""
    found: Results = {}
    for line in text.splitlines():
        if line.startswith("= ") and ": " in line:
            label, value = line[2:].split(": ", 1)
            found.setdefault(label, []).append(value.strip())
    return found


_TRIM = re.compile(r"munmap trim-(head|tail) -")


def steady(lines: list[str]) -> list[str]:
    """A section's lines with each run of trims that directly follows an `mmap` line
    collapsed to one `munmap trim -`.  Which ends a reservation loses depends on where
    the kernel placed it (an aligned placement has no head to cut), but the head and
    tail cuts add up to the alignment less a page, so at least one is always made.  A
    trim anywhere else keeps its head or tail: it is a call the section makes."""
    out: list[str] = []
    collapsing = False
    for line in lines:
        if _TRIM.fullmatch(line):
            if collapsing:
                continue
            if out and out[-1].startswith("mmap "):
                collapsing = True
                line = "munmap trim -"
        else:
            collapsing = False
        out.append(line)
    return out


def load_libcuda(path: Path) -> Libcuda:
    sections: dict[str, list[str]] = {}
    current = None
    for line in path.read_text().splitlines():
        if line.startswith("== "):
            current = line[3:]
            sections[current] = []
        elif current is not None and line and not line.startswith(("#", "= ")):
            sections[current].append(line.split("  #", 1)[0])
    return Libcuda({label: steady(lines) for label, lines in sections.items()}, parse_results(path.read_text()))


# Board state libcuda's behaviour follows, by name, with the nvidia-smi field
# that reads it: libcuda-research's harness/runner.py BOARD, which writes it in
# each export's header as `board <name>=<values>`.  ECC takes part of the
# framebuffer, so cuMemGetInfo's total and the pool reservations follow it.
BOARD = {"ecc": "ecc.mode.current"}
_BOARD = re.compile(r", board (.+)$")
# The nvcc that built a probe's kernels: research reads it from the probe's
# cubins, as kernel_toolkit does from the twin's.
_NVCC = re.compile(r", nvcc ([^,]+)")
_TOOLKIT = re.compile(rb"Cuda compilation tools, release [0-9.]+, V([0-9.]+)")


def export_board(path: Path) -> dict[str, str]:
    """The board state an export was measured in, from its header; empty when unrecorded."""
    m = _BOARD.search(path.read_text().split("\n", 1)[0])
    if m is None:
        return {}
    return dict(item.split("=", 1) for item in m.group(1).split())


# The value has commas of its own ("1,0"); the next field starts after ", ".
_VISIBLE = re.compile(r", visible (\S+?)(?=, |$)")


def export_visible(path: Path) -> str:
    """The CUDA_VISIBLE_DEVICES an export's capture ran with ("unset" when not set); "" when its
    header predates the record."""
    m = _VISIBLE.search(path.read_text().split("\n", 1)[0])
    return m[1] if m else ""


def export_nvcc(path: Path) -> str:
    """The nvcc release(s) that built the probe's kernels, from its export's
    header; "" when the header does not say (no kernels, or an older export)."""
    m = _NVCC.search(path.read_text().split("\n", 1)[0])
    return m[1].strip() if m else ""


_SOURCE = re.compile(r", source ([0-9a-f]+(?:\+dirty)?)")


def export_source(path: Path) -> str:
    """The probe source an export's capture ran, from its header: a content hash of the
    probe and the files it includes (research's runner.probe_content); "" for an export
    made before captures recorded it."""
    m = _SOURCE.search(path.read_text().split("\n", 1)[0])
    return m[1] if m else ""


def kernel_toolkit(binary: Path) -> str:
    """The nvcc release(s) the cubins embedded in `binary` were built with,
    from each one's .note.nv.tkinfo, joined by "/"; "" for none."""
    return "/".join(sorted({m.decode() for m in _TOOLKIT.findall(binary.read_bytes())}))


def board_now(names: list[str]) -> dict[str, str]:
    """Each named state now, as libcuda-research reads it: nvidia-smi's values
    in its GPU order, joined by "/".  A name BOARD cannot read is "unreadable"."""
    state = {}
    for name in names:
        field = BOARD.get(name)
        try:
            out = subprocess.run(["nvidia-smi", f"--query-gpu={field}", "--format=csv,noheader"],
                                 check=True, capture_output=True, text=True).stdout if field else ""
        except (OSError, subprocess.CalledProcessError):
            out = ""
        values = "/".join(line.strip() for line in out.splitlines() if line.strip())
        state[name] = values or ("unreadable" if field is None else "unknown")
    return state


@dataclass
class ProbeDiff:
    labels: list[str]  # libcuda's section labels, in order
    calls: set[str]  # those whose calls libmc does not match (or has no section for)
    results: Pairs  # every printed result, libcuda's values and libmc's
    lines: dict[str, tuple[list[str], list[str]]] = field(default_factory=dict)  # differing: libcuda's, libmc's
    missing: set[str] = field(default_factory=set)  # libcuda's sections the twin never ran


def explain(diff: ProbeDiff, label: str) -> list[str]:
    """A differing section's calls, libcuda's against libmc's, so a difference
    seen once can be explained without reproducing it."""
    theirs, ours = diff.lines.get(label, ([], []))
    return [f"    {line}" for line in difflib.unified_diff(theirs, ours, "libcuda", "libmc", lineterm="", n=1)]


def pair(cuda: Results, mc: Results) -> Pairs:
    labels = list(cuda) + [label for label in mc if label not in cuda]
    return {label: (cuda.get(label, []), mc.get(label, [])) for label in labels}


# ── baseline sets ─────────────────────────────────────────────────────────────


def set_board(base: Path) -> tuple[str, str]:
    """The GPU and driver a baseline set's exports were measured on, from
    their headers, which must all agree."""
    seen = set()
    for path in base.glob("*/*.libcuda"):
        m = _HEADER.match(path.read_text().split("\n", 1)[0])
        if m is None:
            raise ValueError(f"{path.relative_to(ROOT)}: no `cuda: <gpu>, driver <release>,` header")
        seen.add((m["gpu"], m["driver"]))
    if len(seen) != 1:
        raise ValueError(f"{base.relative_to(ROOT)}: exports from {len(seen)} boards: {sorted(seen)}")
    return seen.pop()


def board_loaded() -> tuple[list[str], str]:
    """The names of the GPUs libcuda would see (those CUDA_VISIBLE_DEVICES
    names, by index or UUID), and the loaded driver."""
    try:
        out = subprocess.run(["nvidia-smi", "--query-gpu=uuid,name", "--format=csv,noheader"],
                             check=True, capture_output=True, text=True).stdout
        gpus = [tuple(f.strip() for f in line.split(",", 1)) for line in out.splitlines() if "," in line]
    except (OSError, subprocess.CalledProcessError):
        gpus = []
    names = [name for _, name in gpus]
    visible = [v.strip() for v in os.environ.get("CUDA_VISIBLE_DEVICES", "").split(",") if v.strip()]
    if visible and all(v.isdigit() for v in visible):
        # nvidia-smi numbers by PCI bus, CUDA fastest first unless told
        # otherwise: the two agree on which board an index is only when the
        # boards are alike or CUDA_DEVICE_ORDER=PCI_BUS_ID.
        if len(set(names)) > 1 and os.environ.get("CUDA_DEVICE_ORDER") != "PCI_BUS_ID":
            raise SystemExit("unlike GPUs on this host: set CUDA_DEVICE_ORDER=PCI_BUS_ID so that "
                             "CUDA_VISIBLE_DEVICES' indices name the boards nvidia-smi does")
        names = [names[int(v)] for v in visible if int(v) < len(names)]
    elif visible and all(v.startswith("GPU-") for v in visible):
        names = [name for v in visible for uuid, name in gpus if uuid.startswith(v)]
    # shortcut: MIG and other CUDA_VISIBLE_DEVICES forms count every GPU; parse them when a board needs it.
    try:
        driver = Path("/sys/module/nvidia/version").read_text().strip()
    except OSError:
        driver = "unloaded"
    return names, driver


def describe(base: Path) -> str:
    return "%s, driver %s" % set_board(base)


def pick_set(name: str | None) -> Path:
    """The baseline set to hold the twins to: `name`, or the one measured on
    the loaded board.  SystemExit, naming the gap, when there is none."""
    sets = sorted(p for p in BASELINES.iterdir() if p.is_dir())
    if name is not None:
        if not (BASELINES / name).is_dir():
            raise SystemExit(f"no baseline set {name}: the sets are {', '.join(p.name for p in sets)}")
        return BASELINES / name
    gpus, driver = board_loaded()
    empty = [p for p in sets if not any(p.glob("*/*.libcuda"))]
    if empty:
        print("baseline sets with no exports, ignored: " + ", ".join(p.name for p in empty))
        sets = [p for p in sets if p not in empty]
    for base in sets:
        gpu, release = set_board(base)
        if gpus and all(g == gpu for g in gpus) and release == driver:
            return base
    board = "/".join(gpus) or "no GPU"
    raise SystemExit(f"no baseline set for {board}, driver {driver} (sets: "
                     + ", ".join(f"{p.name} = {describe(p)}" for p in sets)
                     + "): export the probes on this board from libcuda-research into "
                     "tests/parity/baselines/<board>-<driver>/")


def build_has_nvcc(build: Path) -> bool:
    """Whether the build tree found nvcc, and so built the module twins."""
    try:
        cache = (build / "CMakeCache.txt").read_text()
    except OSError:
        return False
    m = re.search(r"^MC_NVCC:\w+=(.*)$", cache, re.M)
    return m is not None and m[1].upper() not in ("", "OFF", "FALSE", "0", "NO", "N") \
        and not m[1].endswith("NOTFOUND")


def run_twin(build: Path, base: Path, probe: str, decoder: parity_trace.Decoder) -> ProbeDiff:
    libcuda = load_libcuda(base / f"{probe}.libcuda")
    with tempfile.NamedTemporaryFile(prefix="parity-", suffix=".trace") as trace:
        out = subprocess.run([str(build / "bin/parity" / probe)], env={**os.environ, "PARITY_TRACE": trace.name},
                             capture_output=True, text=True, timeout=600)
        if out.returncode != 0:
            raise RuntimeError(f"{probe} exited {out.returncode}:\n{out.stderr[-2000:]}")
        mine = {label: steady(lines) for label, lines in parity_trace.sections(Path(trace.name).read_text(),
                                                                                 decoder).items()}
    calls = {label for label, lines in libcuda.sections.items() if mine.get(label) != lines}
    return ProbeDiff(list(libcuda.sections), calls, pair(libcuda.results, parse_results(out.stdout)),
                     {label: (libcuda.sections[label], mine.get(label, [])) for label in calls},
                     {label for label in libcuda.sections if label not in mine})


# ── cards ─────────────────────────────────────────────────────────────────────


@dataclass(frozen=True)
class Difference:
    card: str
    kind: str
    section: str
    text: str
    expects: str = ""
    boards: tuple[str, ...] = ()  # the baseline sets it holds on; empty: every one
    waits: str = ""  # a gap only this later family can close

    def covers(self, label: str) -> bool:
        # A timing entry names one section: a prefix would excuse whatever lands under it.
        if self.kind == "timing":
            return label == self.section
        # Whole segments: `cuMemFree/cuMemAlloc` is not `cuMemFree/cuMemAllocAsync`.
        s = self.section
        return bool(s) and (label == s or label.startswith(s if s.endswith("/") else s + "/"))

    def allows(self, values: list[str]) -> bool:
        """An intended entry's one value, or a timing entry's alternatives (`A | B`)."""
        allowed = {v.strip() for v in self.expects.split(" | ")} if self.kind == "timing" else {self.expects}
        return bool(values) and all(v in allowed for v in values)

    def holds_on(self, base: str) -> bool:
        return not self.boards or base in self.boards


@dataclass(frozen=True)
class Beyond:
    card: str
    ref: str  # the test of a done entry; empty for an idea
    text: str
    boards: tuple[str, ...] = ()  # the baseline sets a label ref holds on; empty: every one


@dataclass(frozen=True)
class Finding:
    card: str
    message: str


def front_matter(text: str) -> dict[str, str]:
    lines = text.splitlines()
    if not lines or lines[0] != "---":
        return {}
    meta = {}
    for line in lines[1:]:
        if line == "---":
            break
        key, _, value = line.partition(":")
        meta[key.strip()] = value.strip()
    return meta


def parse_card(card: str, text: str) -> list[Difference]:
    """The entries of a card's `## Differences` section."""
    entries: list[Difference] = []
    inside = False
    bullet = False
    for n, line in enumerate(text.splitlines(), 1):
        if line.startswith("## "):
            inside = line.strip() == "## Differences"
            continue
        if not inside or not line.strip():
            continue
        if line.startswith("  ") and entries and bullet:
            last = entries.pop()
            entries.append(Difference(last.card, last.kind, last.section, f"{last.text} {line.strip()}".strip(),
                                      last.expects, last.boards, last.waits))
            continue
        bullet = line.startswith("- ")
        if not bullet:
            continue
        m = _ENTRY.match(line)
        if m is None or m["kind"] not in KINDS:
            raise ValueError(f"{card}:{n}: not a difference entry: {line!r} (kinds: {', '.join(KINDS)})")
        if m["expects"] and (m["kind"] not in ("intended", "timing") or not m["section"]):
            raise ValueError(f"{card}:{n}: only an intended or timing entry naming a section takes `expects`: "
                             f"{line!r}")
        if m["kind"] == "gap" and not m["section"]:
            raise ValueError(f"{card}:{n}: a gap names the section that closes it: {line!r}")
        boards = tuple(b.strip() for b in (m["boards"] or "").split(",") if b.strip())
        unknown = [b for b in boards if not (BASELINES / b).is_dir()]
        if unknown:
            raise ValueError(f"{card}:{n}: no baseline set {', '.join(unknown)}: {line!r}")
        waits = m["waits"] or ""
        if waits:
            check_waits(card, n, line, m["kind"], waits)
        entries.append(Difference(card, m["kind"], m["section"] or "", (m["text"] or "").strip(), m["expects"] or "",
                                  boards, waits))
    return entries


def current_family() -> str:
    family = FAMILY.read_text().strip()
    if family not in FAMILY_ORDER:
        raise ValueError(f"{FAMILY}: {family!r} is not a family ({', '.join(FAMILY_ORDER)})")
    return family


def check_waits(card: str, n: int, line: str, kind: str, waits: str) -> None:
    """A gap may wait on a family after its own card's, until that family lands: once FAMILY has
    moved past it, the gap must be closed or restated."""
    own = Path(card).parent.name
    if kind != "gap":
        raise ValueError(f"{card}:{n}: only a gap waits on a family: {line!r}")
    if waits not in FAMILY_ORDER:
        raise ValueError(f"{card}:{n}: {waits!r} is not a family ({', '.join(FAMILY_ORDER)}): {line!r}")
    if own in FAMILY_ORDER and FAMILY_ORDER.index(waits) <= FAMILY_ORDER.index(own):
        raise ValueError(f"{card}:{n}: a gap waits only on a later family than {own}: {line!r}")
    if FAMILY_ORDER.index(current_family()) > FAMILY_ORDER.index(waits):
        raise ValueError(f"{card}:{n}: {waits} has landed ({FAMILY.name} is {current_family()}): "
                         f"close the gap or restate it: {line!r}")


def parse_beyond(card: str, text: str) -> list[Beyond]:
    """The entries of a card's `## Beyond libcuda` section."""
    entries: list[Beyond] = []
    lines: list[tuple[int, str]] = []
    inside = found = False
    for n, line in enumerate(text.splitlines(), 1):
        if line.startswith("## "):
            inside = line.strip() == "## Beyond libcuda"
            found = found or inside
        elif inside:
            lines.append((n, line))
    if not found:
        raise ValueError(f"{card}: no `## Beyond libcuda` section")
    while lines and not lines[-1][1].strip():
        lines.pop()
    while lines and not lines[0][1].strip():
        lines.pop(0)
    if not lines:
        raise ValueError(f"{card}: `## Beyond libcuda` is empty: write \"None\" or entries")
    if not lines[0][1].startswith("- "):
        if not _NONE.match(lines[0][1]) or any(line.startswith("- ") for _, line in lines):
            raise ValueError(f"{card}:{lines[0][0]}: `## Beyond libcuda` is prose starting \"None\", "
                             f"or `- done `<test>`:` and `- idea:` entries: {lines[0][1]!r}")
        return []
    for n, line in lines:
        if not line.strip():
            continue
        if line.startswith("  ") and entries:
            last = entries.pop()
            entries.append(Beyond(last.card, last.ref, f"{last.text} {line.strip()}", last.boards))
            continue
        m = _BEYOND.match(line)
        if m is None:
            raise ValueError(f"{card}:{n}: not a `- done `<test>`: <text>` or `- idea: <text>` entry: {line!r}")
        boards = tuple(b.strip() for b in (m["boards"] or "").split(",") if b.strip())
        unknown = [b for b in boards if not (BASELINES / b).is_dir()]
        if unknown:
            raise ValueError(f"{card}:{n}: no baseline set {', '.join(unknown)}: {line!r}")
        entries.append(Beyond(card, m["ref"] or "", m["text"].strip(), boards))
    return entries


def beyond_untested(path: Path, entries: list[Beyond]) -> list[str]:
    """The done entries whose test is neither a label of the card's probes nor a unit test."""
    meta = front_matter(path.read_text())
    probes = card_probes(meta) if entries and "probe" in meta else []
    labels: dict[str, set[str]] = {}  # baseline set -> the labels of the card's probes there
    for probe in probes:
        for export in BASELINES.glob(f"*/{probe}.libcuda"):
            libcuda = load_libcuda(export)
            labels.setdefault(export.parent.parent.name, set()).update(libcuda.sections, libcuda.results)
    problems = []
    functions = [f.strip() for f in meta.get("functions", "").split(",") if f.strip()]
    for e in entries:
        if not e.ref:
            continue
        if functions and not beyond_functions(e, functions):
            problems.append(f"{e.card}: done `{e.ref}` names none of {', '.join(functions)}: say which it is for")
        unit = _UNIT_REF.match(e.ref)
        if unit:
            src = ROOT / unit["file"]
            definition = rf"^\w[\w \*]*\b{unit['fn']}\([^;]*\)\s*\{{\s*$"
            if not (src.is_file() and re.search(definition, src.read_text(), re.M)):
                problems.append(f"{e.card}: done `{e.ref}`: no such function defined in {unit['file']}")
            continue
        sets = e.boards or tuple(sorted(labels))
        missing = [b for b in sets
                   if not any(label == e.ref or (e.ref.endswith("/") and label.startswith(e.ref))
                              for label in labels.get(b, ()))]
        if not sets or missing:
            problems.append(f"{e.card}: done `{e.ref}` is not a label of {', '.join(probes) or 'the card (no probe)'}"
                            f"{' on ' + ', '.join(missing) if missing else ''} (a whole label, or a prefix ending in /)")
    return problems


def beyond_functions(entry: Beyond, functions: list[str]) -> list[str]:
    """The card functions a done entry exceeds libcuda for: those its text names
    or its label starts with; every one on a single-function card."""
    if len(functions) == 1:
        return functions
    return [f for f in functions if re.search(rf"\b{f}\b", entry.text) or entry.ref.startswith(f"{f}/")]


def cards() -> list[Path]:
    return sorted(p for p in CARDS.glob("*/*.md") if p.name != "README.md")


def card_probes(meta: dict[str, str]) -> list[str]:
    return [meta["probe"]] + [p.strip() for p in meta.get("also", "").split(",") if p.strip()]


def check_card(card: str, entries: list[Difference], diff: ProbeDiff, prefixes: tuple[str, ...]) -> list[Finding]:
    findings: list[Finding] = []
    sections = [label for label in diff.labels if label.startswith(prefixes)]
    pairs = {label: v for label, v in diff.results.items() if label.startswith(prefixes)}
    excuses = [e for e in entries if e.kind in EXCUSES and e.section]

    def excuse(label: str) -> Difference | None:
        return next((e for e in excuses if e.covers(label)), None)

    for label in sections:
        if label in diff.calls and excuse(label) is None:
            findings.append(Finding(card, f"`{label}` differs and no entry explains it"))
    for label, (cuda, mc) in pairs.items():
        if cuda == mc:
            continue
        e = excuse(label)
        if e is None:
            findings.append(Finding(card, f"`{label}` result differs (libcuda {cuda}, libmc {mc}) "
                                          "and no entry explains it"))
        elif e.kind == "intended" and not e.expects:
            findings.append(Finding(card, f"intended `{e.section}` explains `{label}`'s result "
                                          f"(libmc {mc}) without `expects`"))
        elif e.kind == "timing" and not e.expects:
            findings.append(Finding(card, f"timing `{e.section}` explains `{label}`'s result (libmc {mc}) "
                                          "without `expects` listing the values it may take"))
    for e in excuses:
        named = [label for label in sections if e.covers(label)]
        printed = {label: v for label, v in pairs.items() if e.covers(label)}
        if not named and not printed:
            findings.append(Finding(card, f"{e.kind} `{e.section}` names no section the card covers"))
            continue
        if e.expects:
            if not printed:
                findings.append(Finding(card, f"{e.kind} `{e.section}` expects a result its sections do not print"))
            for label, (_, mc) in printed.items():
                if not e.allows(mc):
                    findings.append(Finding(card, f"`{label}` gives {mc}, {e.kind} `{e.section}` "
                                                  f"expects `{e.expects}`"))
        still = any(label in diff.calls for label in named) or any(c != m for c, m in printed.values())
        if e.kind != "timing" and not still:
            findings.append(Finding(card, f"{e.kind} `{e.section}` no longer differs"))
    return findings


def merge(diffs: list[ProbeDiff]) -> ProbeDiff:
    merged = ProbeDiff([], set(), {})
    for d in diffs:
        merged.labels.extend(d.labels)
        merged.calls.update(d.calls)
        merged.missing.update(d.missing)
        for label, (cuda, mc) in d.results.items():
            before = merged.results.get(label, ([], []))
            merged.results[label] = (before[0] + cuda, before[1] + mc)
    return merged


def excusing(base: str) -> list[Difference]:
    """Every entry with a section label that holds on baseline set `base`: libmc's calls
    in the sections they excuse are pinned (pin_excused)."""
    return [e for path in cards() for e in parse_card(str(path.relative_to(PARITY)), path.read_text())
            if e.section and e.kind in ("intended", "timing", "gap") and e.holds_on(base)]


def expected_to_differ(base: str) -> list[Difference]:
    """The intended and timing entries of every card that hold on baseline
    set `base`: sections that may match on one run and still differ on the next."""
    return [e for path in cards() for e in parse_card(str(path.relative_to(PARITY)), path.read_text())
            if e.kind in ("intended", "timing") and e.holds_on(base)]


def record(before: set[str], calls: set[str], keep: list[Difference]) -> list[str]:
    """The baseline to write: what differs now, and what differed before that
    an intended or timing entry expects to differ."""
    return sorted(calls | {label for label in before if any(e.covers(label) for e in keep)})


def check_cards(diffs: dict[str, ProbeDiff], base: str) -> list[Finding]:
    """Every parity card whose probes ran, with the entries that hold on
    baseline set `base`, and every differing result of a probe that ran which
    no parity card covers."""
    findings: list[Finding] = []
    covered: dict[str, list[str]] = {}
    # Sections a card short of parity claims: their functions block in `status`, so a result
    # that differs there is that card's to close, not a failure of the check.
    unfinished: list[str] = []
    for path in cards():
        text = path.read_text()
        meta = front_matter(text)
        names = card_probes(meta)
        prefixes = tuple(p.strip() for p in meta.get("sections", "").split(",") if p.strip())
        if meta.get("status") != "parity":
            unfinished.extend(prefixes)
            continue
        # A probe this run left out (a filter) skips the card; one the set has no
        # export of (not exported there, or EXEMPT, which `status` reports) does
        # not: the card is held to the probes that ran.
        if any(n not in diffs and (BASELINES / base / f"{n}.libcuda").exists() for n in names):
            continue
        ran = [n for n in names if n in diffs]
        if not ran:
            continue
        card = str(path.relative_to(PARITY))
        for name in ran:
            covered.setdefault(name, []).extend(prefixes)
        entries = [e for e in parse_card(card, text) if e.holds_on(base)]
        findings += check_card(card, entries, merge([diffs[n] for n in ran]), prefixes)
    # A probe no parity card answers for has its calls held to the baseline,
    # and its results to nothing yet.
    for name, diff in diffs.items():
        if name not in covered:
            continue
        for label, (cuda, mc) in diff.results.items():
            if cuda != mc and not label.startswith(tuple(covered[name]) + tuple(unfinished)):
                findings.append(Finding(name, f"`{label}` result differs and no parity card covers it"))
    return findings


# ── commands ──────────────────────────────────────────────────────────────────


def cmd_check(args: argparse.Namespace) -> int:
    build = Path(args.build).resolve()
    decoder = parity_trace.Decoder(build / "python/libmc.py")
    base = pick_set(args.baseline)
    regress = base / "regress.json"
    print(f"baseline set {base.name}: {describe(base)}")
    families = args.families or sorted(p.name for p in base.iterdir() if p.is_dir())
    # A family, or one probe of it (`memory/mem_alloc`).
    probes = sorted({f"{fam}/{src.stem}" for fam in families if "/" not in fam
                     for src in (base / fam).glob("*.libcuda")} |
                    {fam for fam in families if "/" in fam and (base / f"{fam}.libcuda").exists()})
    unknown = [f for f in args.families or [] if not any(p == f or p.startswith(f + "/") for p in probes)]
    if unknown:
        raise SystemExit(f"no probe of {', '.join(unknown)} in baseline set {base.name}")
    baseline: dict[str, list[str]] = json.loads(regress.read_text()) if regress.exists() else {}
    diffs: dict[str, ProbeDiff] = {}
    regressions = 0
    keep = expected_to_differ(base.name)
    excuses = excusing(base.name)
    pinned_path = base / EXCUSED
    pinned: dict[str, dict[str, list[list[str]]]] = (json.loads(pinned_path.read_text())
                                                     if pinned_path.exists() else {})
    now: dict[str, str] = {}
    skipped = 0
    for probe in probes:
        if not (build / "bin/parity" / probe).exists():
            if probe.startswith("module/") and not build_has_nvcc(build):
                print(f"{probe}: no twin in this build (the module twins need nvcc): skipped")
                skipped += 1
                continue
            print(f"{probe}: no twin at {build / 'bin/parity' / probe}")
            regressions += 1
            continue
        measured = export_board(base / f"{probe}.libcuda")
        if not measured:
            print(f"{probe}: board state unrecorded: re-export it: not compared")
            regressions += 1
            continue
        now.update(board_now([k for k in measured if k not in now]))
        changed = {k: v for k, v in measured.items() if now[k] != v}
        if changed:
            print(f"{probe}: measured with board " + ", ".join(f"{k}={v}" for k, v in changed.items()) +
                  "; the board has " + ", ".join(f"{k}={now[k]}" for k in changed) + ": not compared")
            regressions += 1
            continue
        # libcuda's calls depend on which GPUs it saw, and in what order.
        seen = export_visible(base / f"{probe}.libcuda")
        visible = os.environ.get("CUDA_VISIBLE_DEVICES") or "unset"
        if seen != visible:
            print(f"{probe}: measured with CUDA_VISIBLE_DEVICES {seen or '(unrecorded: re-export it)'}; "
                  f"this run has {visible}: not compared")
            regressions += 1
            continue
        # Module loads and launches follow the cubin's bytes, which follow the toolkit.
        ours, theirs = kernel_toolkit(build / "bin/parity" / probe), export_nvcc(base / f"{probe}.libcuda")
        if ours and ours != theirs:
            print(f"{probe}: kernels built with nvcc {ours}; libcuda's with "
                  f"{theirs or 'an unrecorded nvcc (re-export the probe)'}: not compared")
            regressions += 1
            continue
        diff = diffs[probe] = run_twin(build, base, probe, decoder)
        for label in sorted(diff.missing):
            print(f"  the twin never ran `{label}`: a twin runs every section of its probe")
            regressions += 1
        regressions += pin_excused(probe, diff, excuses, pinned, args.record)
        before = set(baseline.get(probe, []))
        # A timing entry's section may match on one run and differ on the next:
        # neither is a change.
        varies = {label for label in diff.labels if any(e.kind == "timing" and e.covers(label) for e in keep)}
        worse = [label for label in diff.labels if label in diff.calls and label not in before | varies] \
            if probe in baseline else []
        better = sorted(before - diff.calls - varies)
        same_results = sum(1 for c, m in diff.results.values() if c == m)
        state = "new" if probe not in baseline else "worse" if worse else "better" if better else "same"
        print(f"{probe}: {len(diff.labels) - len(diff.calls)}/{len(diff.labels)} sections match, {state}; "
              f"{same_results}/{len(diff.results)} results match")
        if probe not in baseline and not args.record:
            # Never recorded: its calls are held to nothing until someone looks at them.
            print(f"  no baseline: run parity.py check --record once its differences are explained")
            regressions += 1
        for label in worse:
            print(f"  now differs: {label}")
            print("\n".join(explain(diff, label)))
        for label in better:
            print(f"  now matches: {label}")
        # A baseline that still lists a section now matching would read a later
        # regression there as no change: record it.
        if better and not args.record:
            print("  record the sections that now match: parity.py check --record")
        regressions += len(worse) + (len(better) if not args.record else 0)
        if args.record:
            baseline[probe] = record(before, diff.calls, keep)
    if args.record:
        regress.write_text(json.dumps(dict(sorted(baseline.items())), indent=1) + "\n")
        print(f"recorded {regress.relative_to(ROOT)}")
        pinned_path.write_text(json.dumps({k: v for k, v in sorted(pinned.items()) if v}, indent=1,
                                          sort_keys=True) + "\n")
        print(f"recorded {pinned_path.relative_to(ROOT)}")
    findings = check_cards(diffs, base.name)
    for f in findings:
        print(f"{f.card}: {f.message}")
    if regressions or findings:
        return 1
    if skipped and args.no_skips:
        print(f"{skipped} probe(s) skipped: --no-skips refuses a partial run")
        return 1
    if args.baseline is not None and pick_set(None) != base:
        print(f"not recorded as verified: {base.name} is not the loaded board's set")
    elif args.families or skipped:
        print(f"not recorded as verified: {'only ' + ', '.join(args.families) if args.families else 'probes skipped'}")
    elif write_verified(base):
        print(f"recorded {(base / VERIFIED).relative_to(ROOT)}: every twin passed on these inputs")
    return 0


VERIFIED = "verified.json"
EXCUSED = "excused.json"


def pin_excused(probe: str, diff: ProbeDiff, keep: list[Difference],
                pinned: dict[str, dict[str, list[list[str]]]], record: bool) -> int:
    """Hold libmc's own calls in each section an intended, timing or gap entry excuses to the ones
    recorded (baselines/<set>/excused.json): a section that differs on purpose must not change
    unseen.  A timing entry keeps every variant recorded.  With `record`, the probe's pins are
    rebuilt from this run (timing variants accumulate).  The number of changed sections."""
    mine = pinned.setdefault(probe, {})
    changed = 0
    excused = {}
    for label in sorted(diff.calls - diff.missing):
        e = next((e for e in keep if e.covers(label)), None)
        if e is not None:
            excused[label] = e
    for label, e in excused.items():
        lines = diff.lines[label][1]
        known = mine.get(label, [])
        if lines in known:
            continue
        if record:
            mine[label] = known + [lines] if e.kind == "timing" else [lines]
            continue
        changed += 1
        print(f"  libmc's calls in `{label}` ({e.kind}, {e.card}) are not the pinned ones: review, then "
              "check --record")
        print("\n".join(difflib.unified_diff(known[0] if known else [], lines, "pinned", "libmc", lineterm="", n=1)))
    if record:
        # A timing section that matched this run keeps the variants seen before.
        for label in [k for k in mine if k not in excused and
                      not any(e.kind == "timing" and e.covers(k) for e in keep)]:
            del mine[label]
    return changed


@functools.cache
def verified_inputs(base: Path) -> str:
    """A digest of what a passing `check` on set `base` vouches for: libmc's sources, the twins,
    the cards, the checker and decoder, and the set's exports, baselines and exemptions.  A change to any of them leaves
    the set unverified until its twins pass again on that board."""
    paths = sorted(p for d in (ROOT / "mc", TWINS, CARDS) for p in d.rglob("*") if p.is_file())
    # The checker and the decoder: loosened, they would leave every record standing.
    paths += [ROOT / "tools" / n for n in ("parity.py", "parity_trace.py", "embed_cubins.py")]
    paths += sorted(p for p in base.rglob("*") if p.is_file() and p.name != VERIFIED)
    digest = hashlib.sha256()
    for p in paths:
        digest.update(str(p.relative_to(ROOT)).encode() + b"\0" + p.read_bytes() + b"\0")
    return digest.hexdigest()


def write_verified(base: Path) -> bool:
    """Record that every twin passed on `base` for the current inputs; False when already so."""
    path = base / VERIFIED
    text = json.dumps({"inputs": verified_inputs(base)}, indent=1) + "\n"
    verified_inputs.cache_clear()
    if path.exists() and path.read_text() == text:
        return False
    path.write_text(text)
    return True


def verification_blockers(boards: list[str]) -> list[str]:
    """Each board a status rests on must have passed `check` on the current inputs (H1)."""
    found = []
    for name in boards:
        path = BASELINES / name / VERIFIED
        if not path.exists():
            found.append(f"{name}: the twins never passed there (parity.py check on that board)")
        elif json.loads(path.read_text()).get("inputs") != verified_inputs(BASELINES / name):
            found.append(f"{name}: the twins last passed there on other sources, twins, cards or baselines "
                         "(parity.py check on that board)")
    return found


def render_ledger() -> str:
    entries = [e for path in cards() for e in parse_card(str(path.relative_to(PARITY)), path.read_text())]
    beyond = {path: parse_beyond(str(path.relative_to(PARITY)), path.read_text()) for path in cards()}
    untested = [p for path, b in beyond.items() for p in beyond_untested(path, b)]
    if untested:
        raise ValueError("\n".join(untested))
    titles = {"intended": "libmc differs on purpose", "gap": "libmc does not do it yet",
              "timing": "differs from run to run", "quirk": "libcuda quirks"}
    lines = ["# Ledger", "",
             "Every known difference between libcuda and libmc, and every libcuda quirk,",
             "gathered from the cards' `## Differences` sections, then what libmc does",
             "past libcuda, each with its test, and the ideas not taken up, from their",
             "`## Beyond libcuda` sections.  Generated by",
             "`tools/parity.py ledger`; edit the cards, not this file.", ""]
    for kind in KINDS:
        of_kind = [e for e in entries if e.kind == kind]
        lines += [f"## {titles[kind]} ({len(of_kind)})", ""]
        for e in of_kind:
            where = f" `{e.section}`" if e.section else ""
            where += f" expects `{e.expects}`" if e.expects else ""
            where += f" on {', '.join(e.boards)}" if e.boards else ""
            lines.append(f"- [{Path(e.card).stem}]({e.card}){where}: {e.text}")
        lines.append("")
    done = [b for bs in beyond.values() for b in bs if b.ref]
    ideas = [b for bs in beyond.values() for b in bs if not b.ref]
    lines += [f"## libmc goes beyond libcuda ({len(done)})", ""]
    lines += [f"- [{Path(b.card).stem}]({b.card}) `{b.ref}`{' on ' + ', '.join(b.boards) if b.boards else ''}: {b.text}"
              for b in done]
    lines += ["", f"## Ideas not taken up ({len(ideas)})", ""]
    lines += [f"- [{Path(b.card).stem}]({b.card}): {b.text}" for b in ideas]
    lines.append("")
    return "\n".join(lines)


def cmd_ledger(args: argparse.Namespace) -> int:
    try:
        text = render_ledger()
    except ValueError as e:
        print(e)
        return 1
    if args.check:
        if not LEDGER.exists() or LEDGER.read_text() != text:
            print(f"{LEDGER.relative_to(ROOT)} is out of date: run tools/parity.py ledger")
            return 1
        return 0
    LEDGER.write_text(text)
    print(f"wrote {LEDGER.relative_to(ROOT)}")
    return 0


# ── status ───────────────────────────────────────────────────────────────────


@dataclass
class Status:
    name: str
    family: str
    card: str
    status: str  # undeclared, missing, partial, on par, exceeds
    mc: list[str]
    blockers: list[str]
    unreachable: list[str] = field(default_factory=list)  # claims no board can produce: listed, not blocking
    boards: list[str] = field(default_factory=list)  # the baseline sets its card's probes are compared on
    measured: tuple[int, int] = (0, 0)  # its contract claims probed, of all that apply to it


def api_map() -> dict[str, list[str]]:
    """libcuda function -> the stable libmc symbols mc/api.tsv says replace it."""
    found: dict[str, list[str]] = {}
    for line in API.read_text().splitlines():
        if line.startswith("#") or not line.strip():
            continue
        sym, _node, lib = line.split("\t")
        if lib == "experimental" or lib.startswith("none:"):
            continue
        for name in lib.split(", "):
            found.setdefault(name, []).append(sym)
    return found


def regressed() -> dict[str, dict[str, set[str]]]:
    """Baseline set -> probe -> the sections whose calls differ from libcuda's."""
    return {d.name: {probe: set(labels) for probe, labels in json.loads((d / "regress.json").read_text()).items()}
            for d in sorted(BASELINES.iterdir()) if (d / "regress.json").exists()}


_exports: dict[Path, Libcuda] = {}


def export(path: Path) -> Libcuda:
    if path not in _exports:
        _exports[path] = load_libcuda(path)
    return _exports[path]


def parity_coverage() -> dict[str, list[tuple[str, ...]]]:
    """Probe -> the `sections` prefixes of each status: parity card holding it
    (an empty tuple: every label), the cards whose results check holds."""
    held: dict[str, list[tuple[str, ...]]] = {}
    for path in cards():
        meta = front_matter(path.read_text())
        if meta.get("status") != "parity" or "probe" not in meta:
            continue
        prefixes = tuple(p.strip() for p in meta.get("sections", "").split(",") if p.strip())
        for probe in card_probes(meta):
            held.setdefault(probe, []).append(prefixes)
    return held


def exemptions(base: Path) -> dict[str, str]:
    """A baseline set's probes it cannot hold, each with its reason: `<probe>: <why>` lines of
    baselines/<set>/EXEMPT (`#` starts a comment).  A board short of what a probe needs (a second
    GPU) is exempt from it; every other probe must be exported on every board."""
    path = base / "EXEMPT"
    found: dict[str, str] = {}
    for n, line in enumerate(path.read_text().splitlines() if path.exists() else [], 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        probe, sep, why = line.partition(":")
        if not sep or not why.strip():
            raise ValueError(f"{path}:{n}: not `<probe>: <why>`: {line!r}")
        if (base / f"{probe.strip()}.libcuda").exists():
            raise ValueError(f"{path}:{n}: {probe.strip()} is exported on {base.name}: drop its exemption")
        found[probe.strip()] = why.strip()
    return found


def probe_sets(probe: str) -> tuple[list[Path], list[str]]:
    """The baseline sets holding an export of `probe`, and a blocker for each set that holds none
    and does not exempt it: a function is held on every board or says why not."""
    sets, missing = [], []
    for base in sorted(b for b in BASELINES.iterdir() if b.is_dir()):
        if (base / f"{probe}.libcuda").exists():
            sets.append(base)
        elif probe not in exemptions(base):
            missing.append(f"{probe} not exported on {base.name}: export it there, or exempt it in "
                           f"baselines/{base.name}/EXEMPT with the reason")
    return sets, missing


def label_blockers(label: str, own: list[str], held: dict[str, list[tuple[str, ...]]],
                   sources: dict[str, str] | None = None) -> list[str]:
    """What keeps a claim's label from being compared in libmc: its probe
    (`<family>/<probe>:<label>`, or one of the research card's own) needs a
    twin, an export holding the label on every board it is exported on, a
    recorded baseline there, and a parity card whose sections cover it."""
    probe, _, prefix = label.rpartition(":")
    probes = [probe] if probe else own
    sets = {p: probe_sets(p)[0] for p in probes}
    # The label lives in the probe (of the card's own) whose exports print it.
    probe = next((p for p in probes if any(any(k.startswith(prefix) for k in (*export(b / f"{p}.libcuda").sections,
                                                                         *export(b / f"{p}.libcuda").results))
                                           for b in sets[p])), probes[0] if probes else "")
    if not probe:
        return [f"`{label}`: the research card names no probe"]
    found = []
    if not any((TWINS / f"{probe}{ext}").exists() for ext in (".c", ".cu")):
        found.append(f"no twin of {probe}")
    found += probe_sets(probe)[1]
    for base in sets.get(probe, []):
        lib = export(base / f"{probe}.libcuda")
        if not any(k.startswith(prefix) for k in (*lib.sections, *lib.results)):
            found.append(f"`{prefix}` is in no export of {probe} on {base.name}")
        if sources is not None:
            ran, want = export_source(base / f"{probe}.libcuda"), sources.get(probe, "")
            if ran != want:
                found.append(f"the export of {probe} on {base.name} ran source {ran or '(unrecorded)'}, the "
                             f"catalog's is {want or '(none)'}: re-export it")
        recorded = base / "regress.json"
        if not recorded.exists() or probe not in json.loads(recorded.read_text()):
            found.append(f"{probe} never recorded on {base.name} (parity.py check --record)")
    if not any(not prefixes or prefix.startswith(prefixes) for prefixes in held.get(probe, [])):
        found.append(f"`{prefix}` ({probe}) is held by no status: parity card")
    return found


def check_claim_waits(card: str, claim: dict, family: str) -> None:
    """A claim waits on a later family than its own until that family lands, as a gap does."""
    waits = claim["waits"]
    if waits not in FAMILY_ORDER or (family in FAMILY_ORDER and
                                     FAMILY_ORDER.index(waits) <= FAMILY_ORDER.index(family)):
        raise ValueError(f"{card}: claim {claim['n']} waits on {waits!r}, not a family after {family}")
    if FAMILY_ORDER.index(current_family()) > FAMILY_ORDER.index(waits):
        raise ValueError(f"{card}: claim {claim['n']} waits on {waits}, which has landed ({FAMILY.name} is "
                         f"{current_family()}): measure it or restate it in libcuda-research")


def card_blockers(name: str, card: str, claims: list[dict], regress: dict[str, dict[str, set[str]]],
                  own: list[str] | None = None, held: dict[str, list[tuple[str, ...]]] | None = None,
                  sources: dict[str, str] | None = None) -> list[str]:
    """What keeps a mapped function off par: its claims, each probed label
    compared in libmc (label_blockers; `own` are the research card's probes),
    its libmc card, its twins and the baselines."""
    blockers = []
    unprobed = [c["n"] for c in claims if name in c["applies"] and not c["labels"]
                and not any(c.get(k) for k in ("unreachable", "waits", "na", "untriggered"))]
    if unprobed:
        blockers.append(f"{len(unprobed)} contract claim(s) unprobed ({', '.join(map(str, unprobed[:8]))}"
                        f"{', ...' if len(unprobed) > 8 else ''})")
    held = parity_coverage() if held is None else held
    for c in claims:
        if name in c["applies"]:
            for label in c["labels"]:
                blockers += [b for b in label_blockers(label, own or [], held, sources) if b not in blockers]
    path = CARDS / card
    if not path.exists():
        return blockers + [f"no libmc card {card}"]
    text = path.read_text()
    meta = front_matter(text)
    if meta.get("status") != "parity":
        blockers.append(f"libmc card is status: {meta.get('status', '(none)')}, not parity: its results are held "
                        "to nothing")
    entries = parse_card(card, text)
    prefixes = tuple(p.strip() for p in meta.get("sections", "").split(",") if p.strip())
    for probe in card_probes(meta) if "probe" in meta else []:
        if not any((TWINS / f"{probe}{ext}").exists() for ext in (".c", ".cu")):
            blockers.append(f"no twin of {probe}")
        held_on, missing = probe_sets(probe)
        blockers += [m for m in missing if m not in blockers]
        sets = [b.name for b in held_on]
        for base in sets:
            for label in sorted(regress.get(base, {}).get(probe, ())):
                if prefixes and not label.startswith(prefixes):
                    continue
                if not any(e.kind in EXCUSES and e.covers(label) and e.holds_on(base) for e in entries):
                    blockers.append(f"`{label}` calls differ on {base}, unexplained")
    blockers += [f"gap `{e.section}`" + (f" (waits on {e.waits})" if e.waits else "") for e in entries
                 if e.kind == "gap"]
    return blockers


def card_waits(card: str, family: str, implemented: bool) -> list[str]:
    """A function's wait, from its libmc card's `waits: <family>`: a later family than its own
    that has not landed.  Only a function libmc does not implement waits; a wait on an
    implemented function is stale and raises, as does a card file that is missing."""
    path = CARDS / card
    if not path.exists():
        raise ValueError(f"cards/{card} is missing: every function has a card")
    waits = front_matter(path.read_text()).get("waits", "").strip()
    if not waits:
        return []
    if implemented:
        raise ValueError(f"cards/{card}: waits: {waits!r} is stale, the function is implemented: "
                         "drop the waits front matter")
    if waits not in FAMILY_ORDER or family not in FAMILY_ORDER or \
            FAMILY_ORDER.index(waits) <= FAMILY_ORDER.index(family):
        raise ValueError(f"cards/{card}: waits: {waits!r} is not a later family than {family}")
    if FAMILY_ORDER.index(current_family()) > FAMILY_ORDER.index(waits):
        raise ValueError(f"cards/{card}: waits on {waits}, which has landed ({FAMILY.name} is "
                         f"{current_family()}): implement it or restate why it waits")
    return [f"waits on {waits}"]


def compute_status(catalog: dict, mapping: dict[str, list[str]]) -> list[Status]:
    regress = regressed()
    held = parity_coverage()
    twin_text = "\n".join(p.read_text() for p in sorted(TWINS.glob("*/*.c")) + sorted(TWINS.glob("*/*.cu")))
    strict = set(catalog.get("strict", []))
    out = []
    for f in catalog["functions"]:
        card = f["card"]
        mc = mapping.get(f["name"], [])
        if not mc:
            out.append(Status(f["name"], f["family"], card, "undeclared" if f.get("undeclared") else "missing", [], [],
                              unreachable=card_waits(card, f["family"], implemented=False)))
            continue
        card_waits(card, f["family"], implemented=True)
        research = catalog["cards"].get(card, {})
        claims = research.get("claims", [])
        own = [research["probe"]] + research.get("also", []) if research.get("probe") else []
        blockers = card_blockers(f["name"], card, claims, regress, own, held, catalog.get("probes"))
        if not any(re.search(rf"\b{sym}\b", twin_text) for sym in mc):
            blockers.append(f"no twin calls {', '.join(mc)}: the comparison exercises another symbol")
        if f["family"] not in strict:
            blockers.append(f"family {f['family']} is not strict: its probed marks are judged, not checked "
                            "against printed results")
        text = (CARDS / card).read_text() if (CARDS / card).exists() else ""
        names = [n.strip() for n in front_matter(text).get("functions", "").split(",") if n.strip()] if text else []
        done = any(b.ref and f["name"] in beyond_functions(b, names) for b in parse_beyond(card, text)) if text else False
        mine = [c for c in claims if f["name"] in c["applies"]]
        for c in mine:
            if c.get("waits"):
                check_claim_waits(card, c, f["family"])
        unreachable = ([f"claim {c['n']} unreachable: {c['unreachable']}" for c in mine if c.get("unreachable")] +
                       [f"claim {c['n']} waits on {c['waits']}" for c in mine if c.get("waits")] +
                       [f"claim {c['n']} n/a: {c['na']}" for c in mine if c.get("na")] +
                       [f"claim {c['n']} untriggered: tried " + ", ".join(f"`{x}`" for x in c["untriggered"])
                        for c in mine if c.get("untriggered")])
        meta = front_matter(text) if text else {}
        unreachable += [f"caveat: timing `{e.section}` may differ from run to run"
                        + (f", as `{e.expects}`" if e.expects else "")
                        for e in (parse_card(card, text) if text else []) if e.kind == "timing"]
        boards = sorted({b.name for probe in (card_probes(meta) if "probe" in meta else [])
                         for b in probe_sets(probe)[0]})
        measured = (sum(1 for c in mine if c["labels"]), len(mine))
        blockers += verification_blockers(boards)
        out.append(Status(f["name"], f["family"], card, "partial" if blockers else "exceeds" if done else "on par",
                          mc, blockers, unreachable, boards, measured))
    return out


ORDER = ("exceeds", "on par", "partial", "missing", "undeclared")


def render_status() -> str:
    catalog = json.loads(CATALOG.read_text())
    mapping = api_map()
    known = {f["name"] for f in catalog["functions"]}
    unknown = sorted(n for n in mapping if n not in known)
    if unknown:
        raise ValueError(f"mc/api.tsv names functions libcuda does not export: {', '.join(unknown)}")
    statuses = compute_status(catalog, mapping)
    families = sorted({s.family for s in statuses})
    count = {(fam, st): sum(1 for s in statuses if s.family == fam and s.status == st) for fam in families for st in ORDER}
    lines = ["# Status", "",
             "Every libcuda function's parity, computed by `tools/parity.py status` from",
             "`mc/api.tsv`, the cards, the twins, the baselines and libcuda-research's",
             f"catalog (`catalog.json`: {catalog['libcuda']}, cuda.h {catalog['cuda.h']},",
             f"libcuda-research {catalog['libcuda-research']}).  Edit those, not this file.", "",
             "| family | exceeds | on par | partial | missing | undeclared | total |",
             "|---|---|---|---|---|---|---|"]
    for fam in families + ["all"]:
        row = [sum(count[(f, st)] for f in (families if fam == "all" else [fam])) for st in ORDER]
        lines.append(f"| {fam} | " + " | ".join(map(str, row)) + f" | {sum(row)} |")
    for fam in families:
        lines += ["", f"## {fam}", ""]
        for s in sorted((s for s in statuses if s.family == fam and s.status not in ("missing", "undeclared")),
                        key=lambda s: (ORDER.index(s.status), s.name)):
            held = f"; {s.measured[0]}/{s.measured[1]} claims measured; on {', '.join(s.boards) or 'no board'}"
            lines.append(f"- **{s.name}** ({s.status}; `{'`, `'.join(s.mc)}`{held}; [card](cards/{s.card}))")
            lines += [f"  - {b}" for b in s.blockers]
            lines += [f"  - (not blocking) {u}" for u in s.unreachable]
        missing = [f"`{s.name}`" + (f" ({s.unreachable[0]})" if s.unreachable else "")
                   for s in statuses if s.family == fam and s.status == "missing"]
        if missing:
            lines += ["", f"Missing ({len(missing)}): " + ", ".join(missing) + "."]
        undeclared = [f"`{s.name}`" for s in statuses if s.family == fam and s.status == "undeclared"]
        if undeclared:
            lines += ["", f"Undeclared, no cuda.h declares them ({len(undeclared)}): " + ", ".join(undeclared) + "."]
    return "\n".join(lines) + "\n"


def cmd_status(args: argparse.Namespace) -> int:
    try:
        text = render_status()
    except ValueError as e:
        print(e)
        return 1
    if args.check:
        if not STATUS.exists() or STATUS.read_text() != text:
            print(f"{STATUS.relative_to(ROOT)} is out of date: run tools/parity.py status")
            return 1
        return 0
    STATUS.write_text(text)
    print(f"wrote {STATUS.relative_to(ROOT)}")
    return 0


def _beside_checkout() -> Path:
    """The directory holding the repository's main checkout: a linked worktree's
    ROOT.parent is somewhere inside it (.claude/worktrees), not beside it."""
    out = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--path-format=absolute", "--git-common-dir"],
                         capture_output=True, text=True)
    return Path(out.stdout.strip()).parent.parent if out.returncode == 0 else ROOT.parent


RESEARCH = Path(os.environ.get("LIBCUDA_RESEARCH", _beside_checkout() / "libcuda-research")) / "reverse/parity"
_RESEARCH_COMMIT = re.compile(r", libcuda-research [0-9a-f]+")


def same_export(a: str, b: str) -> bool:
    """Two exports of one capture: equal but for the research commit each was exported at."""
    return _RESEARCH_COMMIT.sub("", a, count=1) == _RESEARCH_COMMIT.sub("", b, count=1)


# What research's catalog export reads, from the root of its repository: the harness and the
# cards, reverse/tools (the pushbuffer decoder's class_catalog) and the driver's class headers
# class_catalog parses.  A pinned export runs in a sparse checkout of just these.
RESEARCH_EXPORT_PATHS = ("reverse/parity", "reverse/tools", "src/common/sdk/nvidia/inc")
PIN_CACHE: Path | None = None  # where pinned catalogs are kept; None: the git dir's parity-research/


def _git(repo: Path, *args: str) -> str:
    out = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True)
    if out.returncode != 0:
        raise ValueError(f"git {' '.join(args)} in {repo}: {out.stderr.strip()}")
    return out.stdout


def _shown(path: Path) -> str:
    """A path as messages name it: from the repository root when under it."""
    return str(path.relative_to(ROOT)) if path.is_relative_to(ROOT) else str(path)


def research_pin() -> str:
    """The libcuda-research commit libmc is pinned to: the one its catalog was exported at."""
    return json.loads(CATALOG.read_text())["libcuda-research"]


def research_commit(research: Path, rev: str) -> str:
    return _git(research, "rev-parse", "--verify", "--quiet", f"{rev}^{{commit}}").strip()


def catalog_at(research: Path, commit: str) -> str:
    """research's catalog export at `commit`, made in a sparse detached worktree of it (its working
    tree is never read) and kept per commit, so a gate pays for it once per pin."""
    cache = PIN_CACHE or Path(_git(ROOT, "rev-parse", "--path-format=absolute", "--git-common-dir").strip()) \
        / "parity-research"
    kept = cache / f"{commit}.json"
    if kept.exists():
        return kept.read_text()
    top = Path(_git(research, "rev-parse", "--show-toplevel").strip())
    here = research.resolve().relative_to(top)
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp) / "research"
        _git(top, "worktree", "add", "--detach", "--no-checkout", str(tree), commit)
        try:
            _git(tree, "sparse-checkout", "set", "--cone", *RESEARCH_EXPORT_PATHS)
            _git(tree, "checkout", "--detach", commit)
            out = subprocess.run([str(tree / here / "parity"), "catalog", "--export"], cwd=tree / here,
                                 capture_output=True, text=True)
        finally:
            _git(top, "worktree", "remove", "--force", str(tree))
    if out.returncode != 0:
        raise ValueError(f"research's catalog --export at {commit[:8]} failed (exit {out.returncode}): "
                         f"{out.stderr.strip()[-500:] or 'no message'}")
    cache.mkdir(parents=True, exist_ok=True)
    kept.write_text(out.stdout)
    return out.stdout


def exports_at(research: Path, commit: str, base: str) -> dict[str, str]:
    """Each export of research's exports/<base>/ at `commit`, by path under it, to its git blob."""
    top = Path(_git(research, "rev-parse", "--show-toplevel").strip())
    where = f"{research.resolve().relative_to(top)}/exports/{base}/"
    found = {}
    for line in _git(top, "ls-tree", "-r", "--full-tree", commit, "--", where).splitlines():
        meta, path = line.split("\t", 1)
        if path.endswith(".libcuda"):
            found[path[len(where):]] = meta.split()[2]
    return found


def research_problems(research: Path) -> tuple[list[str], list[str]]:
    """What in tests/parity was not taken from libcuda-research as it is (H5), at the commit libmc
    pins: a baseline that is not that board's export there, or a catalog other than the one
    research exports there.  Second, the exports research has there that libmc has not adopted
    yet (no twin, no baseline)."""
    pin = research_pin()
    try:
        commit = research_commit(research, pin)
    except ValueError:
        return [f"the pinned libcuda-research commit {pin} ({_shown(CATALOG)}) is not in {research}: "
                "fetch it, or pin another (tools/parity.py pin)"], []
    top = Path(_git(research, "rev-parse", "--show-toplevel").strip())
    problems, pending = [], []
    for base in sorted(b for b in BASELINES.iterdir() if b.is_dir()):
        theirs = exports_at(research, commit, base.name)
        if not theirs:
            problems.append(f"{base.name}: research has no exports/{base.name} at {pin}")
            continue
        mine = {str(f.relative_to(base)): f for f in sorted(base.rglob("*.libcuda"))}
        for rel, f in mine.items():
            if rel not in theirs:
                problems.append(f"{base.name}/{rel}: research has no such export at {pin}")
            elif not same_export(f.read_text(), _git(top, "cat-file", "blob", theirs[rel])):
                problems.append(f"{base.name}/{rel}: differs from research's export at {pin}: "
                                "tools/parity.py pin copies it again")
        pending += [f"{base.name}/{rel}" for rel in sorted(theirs) if rel not in mine]
    try:
        exported = catalog_at(research, commit)
    except ValueError as e:
        problems.append(str(e))
    else:
        if json.loads(exported) != json.loads(CATALOG.read_text()):
            problems.append(f"{_shown(CATALOG)} is not research's catalog at {pin}: "
                            "tools/parity.py pin exports it again")
    return problems, pending


def cmd_research(args: argparse.Namespace) -> int:
    research = Path(args.path) if args.path else RESEARCH
    if not (research / "parity").exists():
        print(f"no libcuda-research checkout at {research}" + (": required" if args.require else ": not compared"))
        return 1 if args.require else 0
    problems, pending = research_problems(research)
    for p in problems:
        print(p)
    if pending:
        print(f"research exports libmc has not adopted ({len(pending)}): " + ", ".join(pending))
    if not problems:
        ahead = _git(research, "rev-list", "--count", f"{research_commit(research, research_pin())}..HEAD", "--",
                     ".").strip()
        if ahead != "0":
            print(f"research has {ahead} commit(s) past the pin {research_pin()}: tools/parity.py pin adopts them")
    return 1 if problems else 0


def cmd_pin(args: argparse.Namespace) -> int:
    """Pin research at `--to` (default its HEAD): its catalog export there, and the baselines libmc
    holds, plus each `--adopt` (<set>/<family>/<probe>), copied from its exports there."""
    research = Path(args.path) if args.path else RESEARCH
    try:
        commit = research_commit(research, args.to)
        catalog = catalog_at(research, commit)
    except ValueError as e:
        print(e)
        return 1
    top = Path(_git(research, "rev-parse", "--show-toplevel").strip())
    wanted = {(b.name, str(f.relative_to(b))) for b in BASELINES.iterdir() if b.is_dir() for f in b.rglob("*.libcuda")}
    for name in args.adopt:
        base, _, rel = name.partition("/")
        wanted.add((base, rel if rel.endswith(".libcuda") else f"{rel}.libcuda"))
    problems, writes = [], {}
    for base in sorted({b for b, _ in wanted}):
        theirs = exports_at(research, commit, base)
        for b, rel in sorted(w for w in wanted if w[0] == base):
            if rel not in theirs:
                problems.append(f"{base}/{rel}: research has no such export at {commit[:8]}")
            else:
                writes[BASELINES / base / rel] = _git(top, "cat-file", "blob", theirs[rel])
    if problems:
        print("\n".join(problems) + "\nnothing pinned")
        return 1
    changed = [p for p, text in writes.items() if not p.exists() or not same_export(p.read_text(), text)]
    for path, text in writes.items():
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
    CATALOG.write_text(catalog)
    print(f"pinned libcuda-research {json.loads(catalog)['libcuda-research']}; baselines changed: "
          + (", ".join(str(p.relative_to(BASELINES)) for p in changed) or "none"))
    print("next: tools/parity.py check (and --record what you have explained), status, ledger, then the gate")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("check", help="run the twins; hold calls to the baseline and results to the cards")
    p.add_argument("--build", required=True, help="the build tree for the loaded driver")
    p.add_argument("--baseline", help="the baseline set (tests/parity/baselines/<set>); default: the loaded board's")
    p.add_argument("families", nargs="*", help="families or probes (memory/mem_alloc); default: every family")
    p.add_argument("--record", action="store_true", help="write the sections that differ now as the baseline")
    p.add_argument("--no-skips", action="store_true", help="fail when a twin is skipped (no nvcc), as the gate does")
    p.set_defaults(func=cmd_check)
    p = sub.add_parser("ledger", help="write LEDGER.md from the cards")
    p.add_argument("--check", action="store_true", help="fail if LEDGER.md is out of date instead")
    p.set_defaults(func=cmd_ledger)
    p = sub.add_parser("status", help="write STATUS.md: every libcuda function's computed parity")
    p.add_argument("--check", action="store_true", help="fail if STATUS.md is out of date instead")
    p.set_defaults(func=cmd_status)
    p = sub.add_parser("research", help="hold the catalog and baselines to libcuda-research's own")
    p.add_argument("--path", help="research's reverse/parity; default: $LIBCUDA_RESEARCH or ../libcuda-research")
    p.add_argument("--require", action="store_true", help="fail without a research checkout")
    p.set_defaults(func=cmd_research)
    p = sub.add_parser("pin", help="pin libcuda-research at a commit: its catalog and the baselines from there")
    p.add_argument("--path", help="research's reverse/parity; default: $LIBCUDA_RESEARCH or ../libcuda-research")
    p.add_argument("--to", default="HEAD", help="the research commit to pin (default: its HEAD)")
    p.add_argument("--adopt", action="append", default=[], metavar="SET/FAMILY/PROBE",
                   help="also copy this export as a new baseline (repeatable)")
    p.set_defaults(func=cmd_pin)
    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
