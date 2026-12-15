#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""libmc's documentation: the handwritten pages in docs/, and the site built
from them and from the parity data.

  lint    every paragraph and list item of docs/ cites something, and every
          citation resolves: a backticked repo path (`mc/gpu/vaspace.c`, a glob
          or `{a,b}` list, `<name>` for any one component, `:symbol` named in
          it), a libmc identifier (`mc_init`, `MC_VAS_UVM`, `mc_demo`) that occurs
          under mc/, tests/ or tools/, a relative link to a file that exists, or a libcuda-research
          link pinned to a commit (`.../libcuda-research/blob/<sha>/...`; one
          on a branch fails, since what it shows can change).  A rename or a
          deleted file fails the lint, and so does a source path not written
          from the repository root.  A table is one block; a line ending in
          `:` is cited by the list that follows it.
  build   stages docs/, the examples (examples/*.c), STATUS.md, LEDGER.md and one reference page per card
          (the function's computed status, libcuda's contract claims from
          catalog.json, the libmc card) and runs `mkdocs build --strict`.
          Nothing generated is checked in.  Needs `pip install -r docs/requirements.txt`.
"""

from __future__ import annotations

import argparse
import glob
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import parity  # noqa: E402

ROOT = parity.ROOT
DOCS = ROOT / "docs"
_TICK = re.compile(r"`([^`\n]+)`")
_LINK = re.compile(r"\]\(([^)\s]+)\)")
_PATH = re.compile(r"^(?:mc|tests|tools|cmake|compat|docs)/[\w./*{},<>-]*(?::\w+)?$")
_SOURCE = re.compile(r"^[\w.<>{},*-]+/[\w./<>{},*-]*\.(?:c|h|cu|cuh|py|sh|cmake|tsv|in|json|\{[\w,]+\})(?::\w+)?$")
_RESEARCH = re.compile(r"^https://github\.com/[\w-]+/libcuda-research/(?:blob|tree)/(?P<ref>[^/]+)/")
_IDENT = re.compile(r"^(?:mcl?_\w+|mc__\w+|MCL?_[A-Z0-9_]+)(?:\(\))?$")

_words: set[str] | None = None


def identifiers() -> set[str]:
    global _words
    if _words is None:
        _words = set()
        # Not this lint's own files, whose docstrings and tests name examples.
        own = {Path(__file__).resolve(), ROOT / "tests/python/test_docs.py"}
        for src in [*(ROOT / "mc").rglob("*"), *(ROOT / "tests").rglob("*"), *(ROOT / "tools").rglob("*")]:
            if src.suffix in (".c", ".h", ".in", ".cu", ".tsv", ".py", ".txt", ".cmake") and src.resolve() not in own:
                _words.update(re.findall(r"\b(?:mcl?_\w+|mc__\w+|MCL?_[A-Z0-9_]+)\b", src.read_text(errors="replace")))
    return _words


def expand(pattern: str) -> list[str]:
    """`{a,b}` alternatives, then `<name>` as any one path component."""
    m = re.search(r"\{([^{}]*)\}", pattern)
    if m:
        return [p for alt in m[1].split(",") for p in expand(pattern[: m.start()] + alt + pattern[m.end():])]
    return [re.sub(r"<[^>]+>", "*", pattern)]


def resolve(token: str) -> str | None:
    """None when a citation resolves, else why not; '' when the token is no citation."""
    if _IDENT.match(token):
        name = token.removesuffix("()")
        return None if name in identifiers() else f"`{token}` occurs nowhere under mc/, tests/ or tools/"
    if not _PATH.match(token):
        return f"`{token}` is not a path from the repository root" if _SOURCE.match(token) else ""
    path, _, symbol = token.partition(":")
    hits = [Path(h) for p in expand(path) for h in glob.glob(str(ROOT / p))]
    if not hits:
        return f"`{path}` does not exist"
    if symbol and not any(h.is_file() and re.search(rf"\b{symbol}\b", h.read_text(errors="replace")) for h in hits):
        return f"`{symbol}` is not in `{path}`"
    return None


def blocks(text: str) -> list[tuple[int, str]]:
    """The paragraphs, list items and tables of a page, with their first line:
    no headings, code blocks or link definitions."""
    out: list[tuple[int, str]] = []
    cur: list[str] = []
    start = 0
    fence = False

    def flush() -> None:
        if cur:
            out.append((start, " ".join(cur)))
            cur.clear()

    for n, line in enumerate(text.splitlines(), 1):
        s = line.strip()
        if s.startswith("```"):
            flush()
            fence = not fence
            continue
        if fence or not s or s.startswith(("#", "<!--")) or re.match(r"^\[[^\]]+\]:", s):
            flush()
            continue
        if re.match(r"^(?:[-*]|\d+\.) ", s) or (cur and s.startswith("|") != cur[-1].startswith("|")):
            flush()
        if not cur:
            start = n
        cur.append(s)
    flush()
    return out


def site_page(path: Path) -> bool:
    """Whether a link target is a page of the built site: under docs/, or one
    `stage` generates (the parity pages and a reference page per card)."""
    try:
        rel = path.relative_to(DOCS)
    except ValueError:
        return False
    if path.exists():
        return True
    if str(rel) in ("parity/status.md", "parity/ledger.md", "examples.md"):
        return True
    return rel.parts[0] == "reference" and (parity.CARDS / Path(*rel.parts[1:])).is_file()


def lint_page(page: Path) -> list[str]:
    rel = page.relative_to(ROOT) if page.is_relative_to(ROOT) else page
    found = []
    text = page.read_text()
    defs = dict(re.findall(r"^\[([^\]]+)\]:\s*(\S+)", text, re.M))
    lead: tuple[int, str] | None = None
    for n, block in blocks(text):
        cites = 0
        for token in _TICK.findall(block):
            why = resolve(token)
            if why:
                found.append(f"{rel}:{n}: {why}")
            elif why is None:
                cites += 1
        targets = _LINK.findall(block) + [defs[r] for r in re.findall(r"\]\[([^\]]+)\]", block) if r in defs]
        for target in targets:
            research = _RESEARCH.match(target)
            if research:
                if re.fullmatch(r"[0-9a-f]{7,40}", research["ref"]):
                    cites += 1
                else:
                    found.append(f"{rel}:{n}: `{target}` is on {research['ref']}, not a commit")
                continue
            target = target.split("#", 1)[0]
            if target and not re.match(r"^[a-z]+:", target):
                if site_page((page.parent / target).resolve()):
                    cites += 1
                else:
                    found.append(f"{rel}:{n}: link to `{target}`, which is no page of the site "
                                 "(cite a repository file in backticks)")
        if lead and not cites:
            found.append(f"{rel}:{lead[0]}: cites nothing, nor does what follows it: {lead[1][:70]}...")
        lead = None
        if not cites and block.endswith(":"):
            lead = (n, block)
        elif not cites:
            found.append(f"{rel}:{n}: cites nothing (a file, a symbol, a test): {block[:70]}...")
    if lead:
        found.append(f"{rel}:{lead[0]}: cites nothing, nor does what follows it: {lead[1][:70]}...")
    return found


def cmd_lint(args: argparse.Namespace) -> int:
    pages = sorted(Path(p).resolve() for p in args.pages) if args.pages else sorted(DOCS.rglob("*.md"))
    found = [f for page in pages for f in lint_page(page)]
    print("\n".join(found) if found else f"docs lint: {len(pages)} pages, every paragraph cites, every citation resolves")
    return 1 if found else 0


# ── build ────────────────────────────────────────────────────────────────────


def reference_page(card: str, statuses: list[parity.Status], catalog: dict) -> str:
    text = (parity.CARDS / card).read_text()
    body = re.sub(r"\A---\n.*?\n---\n", "", text, flags=re.S)
    body = re.sub(r"\A\s*# .*\n", "", body)
    title = card.rsplit("/", 1)[-1].removesuffix(".md")
    lines = [f"# {title}", "", "## Status", ""]
    for s in statuses:
        mc = f" (`{'`, `'.join(s.mc)}`)" if s.mc else ""
        lines.append(f"- **{s.name}**{mc}: {s.status}")
        lines += [f"    - {b}" for b in s.blockers]
        lines += [f"    - (not blocking) {u}" for u in s.unreachable]
    claims = catalog["cards"].get(card, {}).get("claims", [])
    if claims:
        lines += ["", "## libcuda's contract", "",
                  f"What `cuda.h` {catalog['cuda.h']} documents, claim by claim, each with the "
                  f"libcuda-research {catalog['libcuda-research']} probe sections that measure it.", ""]
        for c in claims:
            mark = ("probed: " + ", ".join(f"`{x}`" for x in c["labels"]) if c["labels"]
                    else f"unreachable: {c['unreachable']}" if c.get("unreachable")
                    else f"waits: {c['waits']}" if c.get("waits") else f"n/a: {c['na']}" if c.get("na")
                    else "untriggered: " + ", ".join(f"`{x}`" for x in c["untriggered"]) if c.get("untriggered")
                    else "unprobed")
            lines.append(f"{c['n']}. {c['text']} ({mark})")
    return "\n".join(lines) + "\n\n" + body.lstrip()


EXAMPLES = ROOT / "examples"


def examples_page() -> str:
    """Each examples/*.c program: its header comment as prose, then its code."""
    lines = ["# Examples", "",
             "Short programs on the stable API.  Each is built from `examples/` as",
             "`example_<name>` and runs in the integration matrix (`tools/run_mc_tests.py`),",
             "so the code below compiles and passed on a GPU.", ""]
    for src in sorted(EXAMPLES.glob("*.c")):
        text = src.read_text()
        m = re.match(r"/\*(.*?)\*/\n", text, re.S)
        prose = [re.sub(r"^ ?\* ?", "", l) for l in (m[1] if m else "").splitlines()]
        prose = [l for l in prose if l.strip() and not l.startswith("SPDX")]
        if prose and prose[0].startswith(src.name):
            first = prose[0].split(" — ", 1)[-1]
            prose[0] = first[:1].upper() + first[1:]
        code = text[m.end():] if m else text
        lines += [f"## {src.stem}", "", " ".join(l.strip() for l in prose), "",
                  "```c", code.strip("\n"), "```", ""]
    return "\n".join(lines)


def stage(out: Path) -> None:
    if out.exists():
        shutil.rmtree(out)
    site = out / "docs"
    shutil.copytree(DOCS, site, ignore=shutil.ignore_patterns("requirements.txt"))
    catalog = json.loads(parity.CATALOG.read_text())
    statuses = parity.compute_status(catalog, parity.api_map())
    (site / "examples.md").write_text(examples_page())
    (site / "parity").mkdir(exist_ok=True)
    (site / "parity" / "status.md").write_text(parity.render_status().replace("](cards/", "](../reference/"))
    ledger = parity.LEDGER.read_text()
    (site / "parity" / "ledger.md").write_text(re.sub(r"\]\((?:cards/)?([a-z]+/\w+\.md)", r"](../reference/\1", ledger))
    for path in parity.cards():
        card = str(path.relative_to(parity.CARDS))
        page = site / "reference" / card
        page.parent.mkdir(parents=True, exist_ok=True)
        page.write_text(reference_page(card, [s for s in statuses if s.card == card], catalog))
    shutil.copy(ROOT / "mkdocs.yml", out / "mkdocs.yml")


def cmd_build(args: argparse.Namespace) -> int:
    out = Path(args.out).resolve()
    stage(out)
    mkdocs = shutil.which("mkdocs") or shutil.which("mkdocs", path=str(ROOT / "build" / "docs-venv" / "bin"))
    if mkdocs is None:
        print(f"staged {out}; mkdocs is not installed: pip install -r docs/requirements.txt "
              "(or python3 -m venv build/docs-venv and its pip)")
        return 1
    return subprocess.call([mkdocs, "build", "--strict", "-f", str(out / "mkdocs.yml"), "-d", str(out / "site")])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("lint", help="every paragraph cites, every citation resolves")
    p.add_argument("pages", nargs="*", help="default: every page under docs/")
    p.set_defaults(func=cmd_lint)
    p = sub.add_parser("build", help="stage the site and run mkdocs build --strict")
    p.add_argument("--out", default=str(ROOT / "build" / "docs"), help="staging directory (default build/docs)")
    p.set_defaults(func=cmd_build)
    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
