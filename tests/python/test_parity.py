# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""Host test of tools/parity_trace.py and tools/parity.py (the python-parity
test): a synthetic trace reduces to the lines libcuda-research exports, a
card's entries are held to a comparison, and the twins print what libmc
returned.

    test_parity.py <build>/python/libmc.py
"""

import argparse
import ctypes
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import parity  # noqa: E402
import parity_trace  # noqa: E402


def rm_request(nr: int, size: int) -> int:
    return (3 << 30) | (size << 16) | (ord("F") << 8) | nr


def test_trace(decoder: parity_trace.Decoder) -> None:
    m = decoder.mod
    alloc = m.NVOS64_PARAMETERS(hClass=m.NV01_MEMORY_LOCAL_USER, status=0, flags=0)
    params = m.NV_MEMORY_ALLOCATION_PARAMS(size=0x200000, attr=0x11800000, alignment=0x200000)
    free = m.UVM_FREE_PARAMS(rmStatus=0)
    raw = lambda s: bytes(s).hex()  # noqa: E731
    trace = "\n".join([
        "mark 1 7 begin op/case",
        f"ioctl 2 7 /dev/nvidiactl 0x{rm_request(0x2B, ctypes.sizeof(alloc)):x} 0 0 {raw(alloc)} {raw(params)}",
        f"ioctl 3 8 /dev/nvidiactl 0x{rm_request(0x2B, ctypes.sizeof(alloc)):x} 0 0 {raw(alloc)} -",
        "mmap 4 7 anon 0x10000 0x3000 0x0 0x0",
        "munmap 5 7 - 0x10000 0x1000",
        "munmap 6 7 - 0x12000 0x1000",
        f"ioctl 7 7 /dev/nvidia-uvm 0x{m.UVM_FREE:x} 0 0 {raw(free)} -",
        "ioctl 8 7 /dev/nvidiactl 0xc030462b -1 22 - -",
        "mark 9 7 end op/case",
        "ioctl 10 7 /dev/nvidiactl 0xc030462b -1 22 - -",
    ])
    lines = parity_trace.sections(trace, decoder)
    assert lines == {"op/case": [
        "rm:0x2b 0x40 0x0 alignment=0x200000 attr=0x11800000 flags=0x0 size=0x200000",
        "mmap anon - length=0x3000 prot=0x0",
        "munmap trim-head -",
        "munmap trim-tail -",
        f"uvm:0x{m.UVM_FREE:x} - 0x0",
        "rm:0x2b - EINVAL",
    ]}, lines


def test_steady() -> None:
    both = ["mmap anon - length=0x8000000 prot=0x0", "munmap trim-head -", "munmap trim-tail -", "uvm:0x1 - 0x0"]
    tail = ["mmap anon - length=0x8000000 prot=0x0", "munmap trim-tail -", "uvm:0x1 - 0x0"]
    assert parity.steady(both) == parity.steady(tail) == [
        "mmap anon - length=0x8000000 prot=0x0", "munmap trim -", "uvm:0x1 - 0x0"], parity.steady(both)
    assert parity.steady(["munmap - - length=0x1000"]) == ["munmap - - length=0x1000"]
    # A trim that does not follow an mmap keeps its head and tail.
    stray = ["uvm:0x1 - 0x0", "munmap trim-head -", "munmap trim-tail -", "uvm:0x2 - 0x0"]
    assert parity.steady(stray) == stray, parity.steady(stray)
    run = ["mmap anon - length=0x1000 prot=0x0", "munmap trim-head -", "munmap trim-tail -",
           "uvm:0x1 - 0x0", "munmap trim-tail -"]
    assert parity.steady(run) == ["mmap anon - length=0x1000 prot=0x0", "munmap trim -",
                                  "uvm:0x1 - 0x0", "munmap trim-tail -"], parity.steady(run)


def test_cards() -> None:
    card = "\n".join([
        "## Differences", "",
        "- intended `a/zero` expects `CUDA_SUCCESS`: libmc accepts it.",
        "- gap `a/fill`: not yet.",
        "- gap `a/gone`: fixed since.",
        "- quirk: libcuda's own.",
    ])
    entries = parity.parse_card("x.md", card)
    assert [e.kind for e in entries] == ["intended", "gap", "gap", "quirk"]
    diff = parity.ProbeDiff(
        labels=["a/zero", "a/fill", "a/gone", "a/new"],
        calls={"a/fill", "a/new"},
        results={"a/zero": (["CUDA_ERROR_INVALID_VALUE"], ["CUDA_SUCCESS"]), "a/other": (["1"], ["2"])},
    )
    found = sorted(f.message for f in parity.check_card("x.md", entries, diff, ("a/",)))
    assert found == [
        "`a/new` differs and no entry explains it",
        "`a/other` result differs (libcuda ['1'], libmc ['2']) and no entry explains it",
        "gap `a/gone` no longer differs",
    ], found
    shown = parity.ProbeDiff(["a/x"], {"a/x"}, {}, {"a/x": (["mmap anon", "munmap trim-head"], ["mmap anon"])})
    assert parity.explain(shown, "a/x") == ["    --- libcuda", "    +++ libmc", "    @@ -1,2 +1 @@",
                                            "     mmap anon", "    -munmap trim-head"], parity.explain(shown, "a/x")
    wrong = parity.ProbeDiff(["a/zero"], set(), {"a/zero": (["CUDA_ERROR_INVALID_VALUE"], ["CUDA_ERROR_UNKNOWN"])})
    found = [f.message for f in parity.check_card("x.md", entries[:1], wrong, ("a/",))]
    assert found == ["`a/zero` gives ['CUDA_ERROR_UNKNOWN'], intended `a/zero` expects `CUDA_SUCCESS`"], found
    assert parity.check_cards({}, "a2-615.71.09") == []
    with tempfile.TemporaryDirectory() as tmp:
        root, saved = Path(tmp), (parity.PARITY, parity.cards)
        (root / "m").mkdir()
        front = "---\nfunctions: {}\nstatus: {}\nprobe: m/p\nsections: {}\n---\n\n## Differences\n\nNone.\n"
        (root / "m/a.md").write_text(front.format("cuA", "parity", "a/"))
        (root / "m/b.md").write_text(front.format("cuB", "designed", "b/"))
        parity.PARITY, parity.cards = root, lambda: sorted(root.glob("m/*.md"))
        try:
            odd = {"b/x": (["1"], []), "c/x": (["1"], ["2"])}
            found = [f.message for f in parity.check_cards({"m/p": parity.ProbeDiff([], set(), odd)}, "a2")]
        finally:
            parity.PARITY, parity.cards = saved
        # The designed card's section is its own to close; the unclaimed one fails.
        assert found == ["`c/x` result differs and no parity card covers it"], found
    keep = [e for e in entries if e.kind == "intended"]
    assert parity.record({"a/zero", "a/fill"}, {"a/new"}, keep) == ["a/new", "a/zero"]
    try:
        parity.parse_card("x.md", "## Differences\n\n- gap: someday.")
    except ValueError as e:
        assert "a gap names the section that closes it" in str(e), e
    else:
        raise AssertionError("a gap without a section parsed")
    saved_family = parity.FAMILY
    with tempfile.TemporaryDirectory() as tmp:
        parity.FAMILY = Path(tmp) / "FAMILY"
        parity.FAMILY.write_text("memory\n")
        try:
            waits = parity.parse_card("cards/memory/x.md", "## Differences\n\n- gap `a/fill` (waits: module): later.")
            assert waits[0].waits == "module" and waits[0].section == "a/fill", waits
            for bad, why in [("- gap `a/fill` (waits: init): t.", "a later family"),
                             ("- quirk (waits: module): t.", "only a gap waits"),
                             ("- gap `a/fill` (waits: nowhere): t.", "not a family")]:
                try:
                    parity.parse_card("cards/memory/x.md", "## Differences\n\n" + bad)
                except ValueError as e:
                    assert why in str(e), e
                else:
                    raise AssertionError(f"parsed: {bad}")
            # Once FAMILY moves past module, the waiting gap must be revisited.
            parity.FAMILY.write_text("vmm\n")
            try:
                parity.parse_card("cards/memory/x.md", "## Differences\n\n- gap `a/fill` (waits: module): later.")
            except ValueError as e:
                assert "module has landed" in str(e), e
            else:
                raise AssertionError("a gap waiting on a landed family parsed")
        finally:
            parity.FAMILY = saved_family
    scoped = parity.parse_card("x.md", "## Differences\n\n- gap `a/fill` on a2-615.71.09: there only.")
    assert scoped[0].boards == ("a2-615.71.09",) and scoped[0].section == "a/fill"
    assert scoped[0].holds_on("a2-615.71.09") and not scoped[0].holds_on("h100-pcie-615.71.09")
    assert entries[1].holds_on("h100-pcie-615.71.09")
    try:
        parity.parse_card("x.md", "## Differences\n\n- gap `a/fill` on no-such-board: t.")
    except ValueError as e:
        assert "no baseline set no-such-board" in str(e), e
    else:
        raise AssertionError("an entry naming an unknown baseline set parsed")


def test_beyond() -> None:
    card = "\n".join([
        "---", "probe: memory/mem_free_destroy", "---", "",
        "## Beyond libcuda", "",
        "- done `pool/destroy`: frees at the destroy.",
        "- done `pool/`: a prefix ending in a slash.",
        "- done `tests/unit/mc_va_pool_test.c:test_full_table`: merges",
        "  when the table is full.",
        "- idea: something later.",
        "- done `p`: a bare prefix.",
        "- done `no/such-label`: untested.",
        "- done `tests/unit/mc_va_pool_test.c:no_such_test`: untested.",
        "- done `tests/unit/mc_va_pool_test.c:mc__va_pool_reserve`: called there, not defined.",
        "- done `pool/destroy` on h100-pcie-615.71.09: a set with no export of the probe.",
        "", "## Differences", "",
    ])
    entries = parity.parse_beyond("x.md", card)
    assert [e.ref for e in entries][:4] == ["pool/destroy", "pool/", "tests/unit/mc_va_pool_test.c:test_full_table", ""]
    assert entries[2].text == "merges when the table is full."
    assert entries[-1].boards == ("h100-pcie-615.71.09",)
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "x.md"
        path.write_text(card)
        found = parity.beyond_untested(path, entries)
    assert [f.split("`")[1] for f in found] == [
        "p", "no/such-label", "tests/unit/mc_va_pool_test.c:no_such_test",
        "tests/unit/mc_va_pool_test.c:mc__va_pool_reserve", "pool/destroy"], found
    assert parity.parse_beyond("x.md", "## Beyond libcuda\n\nNone: parity.\n\nA measured note.\n") == []
    for bad in ("Prose about an idea.", "None.\n\n- idea: mixed.", "- maybe: a third kind.", "Nonesense.",
                "- idea:", "- done `a/b`:", "", "- done `a/b` on no-such-set: t."):
        try:
            parity.parse_beyond("x.md", f"## Beyond libcuda\n\n{bad}\n")
        except ValueError:
            continue
        raise AssertionError(f"parsed: {bad!r}")
    try:
        parity.parse_beyond("x.md", "## Differences\n")
    except ValueError:
        pass
    else:
        raise AssertionError("a card without the section parsed")


def test_status() -> None:
    claims = [{"n": 1, "text": "a", "labels": ["pool/free"], "applies": ["cuMemFreeAsync"]},
              {"n": 2, "text": "b", "labels": [], "applies": ["cuMemFreeAsync"]},
              {"n": 3, "text": "c", "labels": [], "applies": ["cuOther"]}]
    card = "memory/cuMemFreeAsync.md"
    found = parity.card_blockers("cuMemFreeAsync", card, claims, {})
    assert found[0] == "1 contract claim(s) unprobed (2)", found
    assert "gap `alive/sync-own` (waits on module)" in found and not any("unexplained" in b for b in found), found
    regress = {"a2-615.71.09": {"memory/mem_free_destroy": {"alive/sync-own", "pool/destroy"}}}
    found = parity.card_blockers("cuMemFreeAsync", card, claims, regress)
    assert "`pool/destroy` calls differ on a2-615.71.09, unexplained" in found, found
    assert "`alive/sync-own` calls differ on a2-615.71.09, unexplained" not in found, found
    assert parity.card_blockers("cuX", "memory/no-such-card.md", [], {}) == ["no libmc card memory/no-such-card.md"]
    # Marked claims are not unprobed; a wait must name a later family, until that family lands.
    marked = [{"n": 4, "text": "d", "labels": [], "applies": ["cuMemFreeAsync"], "waits": "module"},
              {"n": 5, "text": "e", "labels": [], "applies": ["cuMemFreeAsync"], "na": "advice"},
              {"n": 6, "text": "f", "labels": [], "applies": ["cuMemFreeAsync"], "unreachable": "no Tegra"}]
    found = parity.card_blockers("cuMemFreeAsync", card, claims[:1] + marked, {})
    assert not any("unprobed" in b for b in found), found
    saved_family = parity.FAMILY
    with tempfile.TemporaryDirectory() as tmp:
        parity.FAMILY = Path(tmp) / "FAMILY"
        parity.FAMILY.write_text("memory\n")
        try:
            parity.check_claim_waits(card, marked[0], "memory")
            for claim, family, why in [(marked[0], "vmm", "not a family after"),
                                       ({"n": 7, "waits": "copy"}, "memory", "has landed")]:
                if why == "has landed":
                    parity.FAMILY.write_text("module\n")
                try:
                    parity.check_claim_waits(card, claim, family)
                except ValueError as e:
                    assert why in str(e), e
                else:
                    raise AssertionError(f"accepted {claim} in {family}")
        finally:
            parity.FAMILY = saved_family
    # A done entry exceeds libcuda for the functions it names or its label starts with.
    two = ["cuA", "cuB"]
    assert parity.beyond_functions(parity.Beyond("c", "cuB/x", "faster", ()), two) == ["cuB"]
    assert parity.beyond_functions(parity.Beyond("c", "t/x", "`cuA` is faster", ()), two) == ["cuA"]
    assert parity.beyond_functions(parity.Beyond("c", "t/x", "faster", ()), two) == []
    assert parity.beyond_functions(parity.Beyond("c", "t/x", "faster", ()), ["cuA"]) == ["cuA"]
    # A probed label counts only once libmc compares it.
    held = parity.parity_coverage()
    lost = parity.label_blockers("memory/no_such_probe:x/y", [], held)
    assert lost[0] == "no twin of memory/no_such_probe", lost
    assert lost[-1] == "`x/y` (memory/no_such_probe) is held by no status: parity card", lost
    assert all("memory/no_such_probe not exported on" in b for b in lost[1:-1]) and len(lost) > 2, lost
    real = parity.label_blockers("pool/destroy", ["memory/mem_free_destroy"], held)
    assert not any("twin" in b or "no board" in b or "on a2-615.71.09" in b for b in real), real
    stale = parity.label_blockers("pool/destroy", ["memory/mem_free_destroy"], held,
                                  {"memory/mem_free_destroy": "0000000"})
    assert any("the catalog's is 0000000: re-export it" in b for b in stale), stale
    typo = parity.label_blockers("pool/destroyed-typo", ["memory/mem_free_destroy"], held)
    assert "`pool/destroyed-typo` is in no export of memory/mem_free_destroy on a2-615.71.09" in typo, typo
    mapping = parity.api_map()
    assert mapping["cuMemFreeAsync"] == ["mc_free_async"] and "cuMemHostUnregister" in mapping
    assert not any(n.startswith("none") or n == "experimental" for n in mapping)
    catalog = {"functions": [{"name": "cuMemFreeAsync", "family": "memory", "card": card},
                             {"name": "cuGraphLaunch", "family": "graph", "card": "graph/graph_kernel_exec.md"}],
               "cards": {card: {"claims": claims}}}
    statuses = {s.name: s for s in parity.compute_status(catalog, mapping)}
    assert statuses["cuGraphLaunch"].status == "missing" and statuses["cuMemFreeAsync"].status == "partial"
    # An unimplemented function no header declares is undeclared, not missing.
    graph_launch = next(f for f in catalog["functions"] if f["name"] == "cuGraphLaunch")
    graph_launch["undeclared"] = True
    assert {s.name: s for s in parity.compute_status(catalog, mapping)}["cuGraphLaunch"].status == "undeclared"
    del graph_launch["undeclared"]
    assert any(b.startswith("family memory is not strict") for b in statuses["cuMemFreeAsync"].blockers)
    catalog["strict"] = ["memory"]
    statuses = {s.name: s for s in parity.compute_status(catalog, mapping)}
    assert not any(b.startswith("family") for b in statuses["cuMemFreeAsync"].blockers)
    # An unreachable code does not block, and is listed.
    claims[1]["unreachable"] = "no board has an external device"
    found = parity.card_blockers("cuMemFreeAsync", card, claims, {})
    assert not any("unprobed" in b for b in found), found
    statuses = {s.name: s for s in parity.compute_status(catalog, mapping)}
    listed = statuses["cuMemFreeAsync"].unreachable
    assert listed[0] == "claim 2 unreachable: no board has an external device", listed
    assert "caveat: timing `pool-running/sync-other` may differ from run to run" in listed, listed
    # An untriggered code does not block either: it lists the sections that tried.
    del claims[1]["unreachable"]
    claims[1]["untriggered"] = ["oom/rlimit-as", "oom/dmem"]
    assert not any("unprobed" in b for b in parity.card_blockers("cuMemFreeAsync", card, claims, {}))
    statuses = {s.name: s for s in parity.compute_status(catalog, mapping)}
    assert statuses["cuMemFreeAsync"].unreachable[0] == "claim 2 untriggered: tried `oom/rlimit-as`, `oom/dmem`"


def test_research_beside_checkout() -> None:
    """libcuda-research is found beside the main checkout, from a linked worktree too."""
    saved = parity.ROOT
    with tempfile.TemporaryDirectory() as tmp:
        main = Path(tmp) / "src" / "libmc"
        main.mkdir(parents=True)
        subprocess.run(["git", "init", "-q", str(main)], check=True)
        subprocess.run(["git", "-C", str(main), "-c", "user.name=t", "-c", "user.email=t@t", "-c",
                        "commit.gpgsign=false", "commit", "-q", "--allow-empty", "-m", "x"], check=True)
        linked = main / ".claude" / "worktrees" / "agent"
        subprocess.run(["git", "-C", str(main), "worktree", "add", "-q", "--detach", str(linked)], check=True)
        try:
            for root in (main, linked):
                parity.ROOT = root
                assert parity._beside_checkout() == Path(tmp).resolve() / "src", (root, parity._beside_checkout())
        finally:
            parity.ROOT = saved


def test_research_pin() -> None:
    """libmc holds the catalog and baselines to research at its pinned commit, whatever research's
    HEAD; pin adopts a newer commit, its exports and new ones."""
    saved = (parity.CATALOG, parity.BASELINES, parity.PIN_CACHE)
    with tempfile.TemporaryDirectory() as tmp:
        top = Path(tmp) / "research"
        research = top / "reverse" / "parity"
        (research / "exports" / "a2" / "fam").mkdir(parents=True)
        tool = research / "parity"
        tool.write_text('#!/bin/sh\nprintf \'{"libcuda-research": "%s", "n": %s}\\n\' '
                        '"$(git rev-parse --short HEAD)" "$(cat n)"\n')
        tool.chmod(0o755)
        g = lambda *a: subprocess.run(["git", "-C", str(top), "-c", "user.name=t", "-c", "user.email=t@t", "-c",
                                       "commit.gpgsign=false", *a], check=True, capture_output=True)  # noqa: E731
        g("init", "-q")
        (research / "n").write_text("1")
        export = research / "exports" / "a2" / "fam" / "p.libcuda"
        export.write_text("# fam/p, libcuda-research aaaa\n== s\n= s: CUDA_SUCCESS\n")
        g("add", "-A")
        g("commit", "-q", "-m", "one")
        mine = Path(tmp) / "libmc"
        (mine / "a2" / "fam").mkdir(parents=True)
        parity.BASELINES, parity.CATALOG, parity.PIN_CACHE = mine, mine / "catalog.json", Path(tmp) / "cache"
        args = argparse.Namespace(path=str(research), to="HEAD", adopt=["a2/fam/p"])
        try:
            assert parity.cmd_pin(args) == 0
            assert (mine / "a2" / "fam" / "p.libcuda").read_text() == export.read_text()
            assert parity.research_problems(research) == ([], [])
            # Research moves on, uncommitted and committed: the pin still holds.
            export.write_text("# fam/p, libcuda-research bbbb\n== s\n= s: CUDA_ERROR_INVALID_VALUE\n")
            (research / "exports" / "a2" / "fam" / "q.libcuda").write_text("# fam/q\n")
            (research / "n").write_text("2")
            assert parity.research_problems(research) == ([], [])
            g("add", "-A")
            g("commit", "-q", "-m", "two")
            assert parity.research_problems(research) == ([], [])
            # pin adopts the new commit: the changed baseline, the catalog; q is pending until adopted.
            assert parity.cmd_pin(argparse.Namespace(path=str(research), to="HEAD", adopt=[])) == 0
            assert "INVALID_VALUE" in (mine / "a2" / "fam" / "p.libcuda").read_text()
            assert json.loads(parity.CATALOG.read_text())["n"] == 2
            assert parity.research_problems(research) == ([], ["a2/fam/q.libcuda"])
            # A baseline edited by hand, and a pin research lacks, are caught.
            (mine / "a2" / "fam" / "p.libcuda").write_text("edited\n")
            assert any("differs" in p for p in parity.research_problems(research)[0])
            parity.CATALOG.write_text(json.dumps({"libcuda-research": "0123abcd"}))
            assert "not in" in parity.research_problems(research)[0][0]
            # Adopting an export research lacks writes nothing.
            assert parity.cmd_pin(argparse.Namespace(path=str(research), to="HEAD", adopt=["a2/fam/none"])) == 1
            assert json.loads(parity.CATALOG.read_text())["libcuda-research"] == "0123abcd"
        finally:
            parity.CATALOG, parity.BASELINES, parity.PIN_CACHE = saved


def test_baseline_sets() -> None:
    """A set is picked by the board its exports name; none matching is a gap."""
    a2 = parity.BASELINES / "a2-615.71.09"
    assert parity.set_board(a2) == ("NVIDIA A2", "615.71.09")
    loaded = parity.board_loaded
    try:
        parity.board_loaded = lambda: (["NVIDIA A2", "NVIDIA A2"], "615.71.09")
        assert parity.pick_set(None) == a2
        for board in ((["NVIDIA A2"], "620.85.02"), (["NVIDIA A2", "NVIDIA L4"], "615.71.09"), ([], "615.71.09")):
            parity.board_loaded = lambda board=board: board
            try:
                parity.pick_set(None)
            except SystemExit as e:
                assert "no baseline set for" in str(e) and "export the probes" in str(e), e
            else:
                raise AssertionError(f"a set was picked for {board}")
    finally:
        parity.board_loaded = loaded
    assert parity.pick_set("a2-615.71.09") == a2


def test_export_board() -> None:
    with tempfile.TemporaryDirectory() as d:
        old, new = Path(d) / "old.libcuda", Path(d) / "new.libcuda"
        old.write_text("# memory/x cuda: NVIDIA A2, driver 615.71.09, 2026-12-09, libcuda-research 1234\n")
        new.write_text("# memory/x cuda: NVIDIA A2, driver 615.71.09, 2026-12-11, libcuda-research 5678, "
                       "board ecc=Disabled/Disabled mig=x\n")
        assert parity.export_board(old) == {}
        assert parity.export_board(new) == {"ecc": "Disabled/Disabled", "mig": "x"}
    assert parity.board_now(["no-such-state"]) == {"no-such-state": "unreadable"}


def test_toolkit() -> None:
    with tempfile.TemporaryDirectory() as d:
        export, twin, plain = Path(d) / "x.libcuda", Path(d) / "twin", Path(d) / "plain"
        export.write_text("# module/x cuda: NVIDIA A2, driver 615.71.09, 2026-12-13, libcuda-research 1234, "
                          "nvcc 13.2.86, board ecc=Enabled/Enabled\n")
        twin.write_bytes(b"\x7fELF..ptxas\0Cuda compilation tools, release 13.2, V13.2.86\0Build ...")
        plain.write_bytes(b"\x7fELF no kernels")
        assert parity.export_nvcc(export) == "13.2.86"
        assert parity.export_board(export) == {"ecc": "Enabled/Enabled"}
        export.write_text("# memory/x cuda: NVIDIA A2, driver 615.71.09, 2026-12-13, libcuda-research 1234\n")
        assert parity.export_nvcc(export) == ""
        assert parity.kernel_toolkit(twin) == "13.2.86"
        assert parity.kernel_toolkit(plain) == ""
        for header, visible in ((", visible 1,0, board ecc=Enabled/Enabled", "1,0"), (", visible 1", "1"),
                                (", visible unset, nvcc 13.2.86", "unset"), ("", "")):
            export.write_text(f"# memory/x cuda: NVIDIA A2, driver 615.71.09, 2026-12-13{header}\n")
            assert parity.export_visible(export) == visible


TWINS = Path(__file__).resolve().parents[1] / "parity/twins"
LITERAL = re.compile(r'"CUDA_(SUCCESS|ERROR_\w+)"')
WAIVER = "parity: literal status"
HAND_RESULT = re.compile(r'printf\(\s*"= ')


def test_twins_print_what_libmc_returned() -> None:
    """A twin that prints "CUDA_SUCCESS" as a literal matches libcuda whatever
    libmc did, so statuses go through parity_mc_status; a line that must spell
    one out says why with `parity: literal status`.  Results go through
    PARITY_RESULT, never a hand-written `= label: value` line, so the cards can
    name every one."""
    twins = sorted(t for t in TWINS.glob("*/*.c") if t.parent.name != "include")
    assert len(twins) > 1, twins
    literal = [f"{t.relative_to(TWINS)}:{n}" for t in twins for n, line in enumerate(t.read_text().splitlines(), 1)
               if LITERAL.search(line) and WAIVER not in line]
    assert literal == [], f"print the status with parity_mc_status: {literal}"
    by_hand = [f"{t.relative_to(TWINS)}:{n}" for t in twins for n, line in enumerate(t.read_text().splitlines(), 1)
               if HAND_RESULT.search(line)]
    assert by_hand == [], f"print results with PARITY_RESULT: {by_hand}"
    assert LITERAL.search('PARITY_RESULT(l, "%s", "CUDA_SUCCESS");')
    assert HAND_RESULT.search('    printf("= cuX/a: %s\\n", v);')


def test_every_board() -> None:
    """A probe is exported on every baseline set, or the set exempts it with a reason (H2)."""
    saved = parity.BASELINES
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for board in ("a2", "h100"):
            (root / board / "memory").mkdir(parents=True)
        (root / "a2/memory/p.libcuda").write_text("# memory/p cuda: A2, driver 1,\n")
        parity.BASELINES = root
        try:
            held, missing = parity.probe_sets("memory/p")
            assert [b.name for b in held] == ["a2"] and len(missing) == 1 and "h100" in missing[0], missing
            (root / "h100/EXEMPT").write_text("# one GPU\nmemory/p: needs two GPUs\n")
            assert parity.probe_sets("memory/p")[1] == []
            for bad, why in [("memory/p\n", "not `<probe>: <why>`"), ("memory/p: \n", "not `<probe>: <why>`")]:
                (root / "h100/EXEMPT").write_text(bad)
                try:
                    parity.exemptions(root / "h100")
                except ValueError as e:
                    assert why in str(e), e
                else:
                    raise AssertionError(f"accepted {bad!r}")
            (root / "a2/EXEMPT").write_text("memory/p: stale\n")
            try:
                parity.exemptions(root / "a2")
            except ValueError as e:
                assert "drop its exemption" in str(e), e
            else:
                raise AssertionError("an exemption of an exported probe was accepted")
        finally:
            parity.BASELINES = saved


def test_verified() -> None:
    """A set's status rests on a passing check of the current inputs (H1)."""
    saved = parity.BASELINES
    with tempfile.TemporaryDirectory(dir=parity.ROOT / "build") as tmp:
        root = Path(tmp)
        (root / "a2/memory").mkdir(parents=True)
        (root / "a2/memory/p.libcuda").write_text("export\n")
        parity.BASELINES = root
        parity.verified_inputs.cache_clear()
        try:
            assert "never passed" in parity.verification_blockers(["a2"])[0]
            assert parity.write_verified(root / "a2") and not parity.write_verified(root / "a2")
            assert parity.verification_blockers(["a2"]) == []
            (root / "a2/memory/p.libcuda").write_text("export again\n")
            parity.verified_inputs.cache_clear()
            assert "other sources" in parity.verification_blockers(["a2"])[0]
        finally:
            parity.BASELINES = saved
            parity.verified_inputs.cache_clear()


def test_pinned() -> None:
    """Timing names one section and the values it may take; excused sections keep libmc's calls (H3, H4)."""
    entries = parity.parse_card("x.md", "\n".join([
        "## Differences", "",
        "- timing `t/x`: placement varies.",
        "- timing `t/v` expects `CUDA_SUCCESS | CUDA_ERROR_NOT_READY`: a race.",
        "- intended `i/`: libmc trims once.",
    ]))
    timing, values, intended = entries
    assert timing.covers("t/x") and not timing.covers("t/x/more")
    # Whole segments: `i/a` covers `i/a/b`, not `i/ab`.
    seg = parity.parse_card("y.md", "## Differences\n\n- gap `i/a`: not yet.\n")[0]
    assert seg.covers("i/a") and seg.covers("i/a/b") and not seg.covers("i/ab")
    assert intended.covers("i/x") and not intended.covers("j/x")
    assert values.allows(["CUDA_SUCCESS"]) and values.allows(["CUDA_ERROR_NOT_READY"])
    assert not values.allows(["CUDA_ERROR_UNKNOWN"]) and not values.allows([])
    diff = parity.ProbeDiff(["t/x", "t/v"], {"t/x"}, {"t/x": (["CUDA_SUCCESS"], ["CUDA_ERROR_UNKNOWN"]),
                                                       "t/v": (["CUDA_SUCCESS"], ["CUDA_ERROR_NOT_READY"])},
                            {"t/x": (["a"], ["b"])})
    found = [f.message for f in parity.check_card("x.md", [timing, values], diff, ("t/",))]
    assert found == ["timing `t/x` explains `t/x`'s result (libmc ['CUDA_ERROR_UNKNOWN']) without `expects` "
                     "listing the values it may take"], found
    # libmc's calls in an excused section are pinned; a timing section keeps each variant recorded.
    run = parity.ProbeDiff(["t/x", "i/a"], {"t/x", "i/a"}, {}, {"t/x": (["a"], ["b"]), "i/a": (["a"], ["c"])})
    pinned: dict = {}
    assert parity.pin_excused("p", run, entries, pinned, record=False) == 2
    assert parity.pin_excused("p", run, entries, pinned, record=True) == 0
    assert pinned == {"p": {"t/x": [["b"]], "i/a": [["c"]]}}, pinned
    assert parity.pin_excused("p", run, entries, pinned, record=False) == 0
    other = parity.ProbeDiff(["t/x", "i/a"], {"t/x", "i/a"}, {}, {"t/x": (["a"], ["b2"]), "i/a": (["a"], ["c2"])})
    assert parity.pin_excused("p", other, entries, pinned, record=False) == 2
    parity.pin_excused("p", other, entries, pinned, record=True)
    assert pinned["p"] == {"t/x": [["b"], ["b2"]], "i/a": [["c2"]]}, pinned
    # A record run where the timing section matched keeps its variants; the
    # intended one, gone, is dropped.
    matched = parity.ProbeDiff(["t/x", "i/a"], set(), {}, {})
    parity.pin_excused("p", matched, entries, pinned, record=True)
    assert pinned["p"] == {"t/x": [["b"], ["b2"]]}, pinned
    # A gap's section is pinned as well.
    gap = parity.parse_card("z.md", "## Differences\n\n- gap `g/a`: not yet.\n")
    gapped = parity.ProbeDiff(["g/a"], {"g/a"}, {}, {"g/a": (["a"], ["d"])})
    assert parity.pin_excused("r", gapped, gap, {}, record=False) == 1
    # A section the twin never ran is not pinned: check fails it outright.
    gone = parity.ProbeDiff(["i/a"], {"i/a"}, {}, {"i/a": (["a"], [])}, {"i/a"})
    assert parity.pin_excused("q", gone, entries, {}, record=False) == 0


def test_card_waits() -> None:
    """A missing function's card may wait on a later family that has not landed."""
    saved = parity.CARDS
    with tempfile.TemporaryDirectory() as d:
        parity.CARDS = Path(d)
        try:
            (Path(d) / "stream").mkdir()
            card = Path(d) / "stream/c.md"
            card.write_text("---\nfamily: stream\nwaits: graph\n---\n")
            assert parity.card_waits("stream/c.md", "stream", implemented=False) == ["waits on graph"]
            # A missing card is an error, not an empty wait.
            try:
                parity.card_waits("stream/none.md", "stream", implemented=False)
                raise AssertionError("a missing card accepted")
            except ValueError:
                pass
            # A wait on an implemented function is stale.
            try:
                parity.card_waits("stream/c.md", "stream", implemented=True)
                raise AssertionError("a stale wait accepted")
            except ValueError:
                pass
            card.write_text("---\nfamily: stream\n---\n")
            assert parity.card_waits("stream/c.md", "stream", implemented=True) == []
            for bad in ("init", "stream", "nonsense"):
                card.write_text(f"---\nfamily: stream\nwaits: {bad}\n---\n")
                try:
                    parity.card_waits("stream/c.md", "stream", implemented=False)
                    raise AssertionError(f"waits: {bad} accepted")
                except ValueError:
                    pass
        finally:
            parity.CARDS = saved


def main(bindings: str) -> None:
    test_trace(parity_trace.Decoder(Path(bindings)))
    test_steady()
    test_cards()
    test_beyond()
    test_status()
    test_export_board()
    test_toolkit()
    test_research_beside_checkout()
    test_research_pin()
    test_baseline_sets()
    test_every_board()
    test_verified()
    test_pinned()
    test_card_waits()
    test_twins_print_what_libmc_returned()
    print("ok")


if __name__ == "__main__":
    main(sys.argv[1])
