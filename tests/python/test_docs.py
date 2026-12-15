# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""Host test of tools/docs.py's lint (the python-docs test): what counts as a
citation, what fails, and how a page splits into blocks."""

import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import docs  # noqa: E402

PIN = "https://github.com/o/libcuda-research/blob/0123abc/docs/x.md"


def lint(text: str) -> list[str]:
    with tempfile.TemporaryDirectory() as tmp:
        page = Path(tmp) / "p.md"
        page.write_text(text)
        return [f.split(": ", 1)[1] for f in docs.lint_page(page)]


def main() -> None:
    assert docs.resolve("mc/gpu/vaspace.c") is None
    assert docs.resolve("mc/gpu/vaspace.c:add_hole") is None
    assert docs.resolve("mc/hal/{detect,registry}.c") is None
    assert docs.resolve("mc/arch/<name>/") is None
    assert docs.resolve("mc_init") is None and docs.resolve("mc_init()") is None
    assert docs.resolve("MC_FEAT_XFER_SM") is None
    assert docs.resolve("mc/gpu/vaspace.c:no_such_symbol") == "`no_such_symbol` is not in `mc/gpu/vaspace.c`"
    assert docs.resolve("mc/gpu/gone.c") == "`mc/gpu/gone.c` does not exist"
    assert docs.resolve("mc_demo") is None  # a test program, tests/mc/mc_demo.c
    absent = "mc_no_such_" + "function"  # split, so this file does not define it
    assert docs.resolve(absent) == f"`{absent}` occurs nowhere under mc/, tests/ or tools/"
    assert docs.resolve("gpu/vaspace.c") == "`gpu/vaspace.c` is not a path from the repository root"
    assert docs.resolve("LAUNCH_DMA") == "" and docs.resolve("0x210") == ""

    assert lint("Cites `mc_init`.\n") == []
    assert lint("Cites nothing.\n")[0].startswith("cites nothing")
    assert len(lint("A `mc_init` paragraph.\n\nAnother, uncited.\n")) == 1
    assert lint("Lead-in:\n\n- item `mc_init`\n") == []
    assert lint("Lead-in:\n\n- item\n")[0].startswith("cites nothing")
    assert lint("```sh\nanything\n```\n") == []
    assert lint("| a | b |\n|---|---|\n| x | `mc_init` |\n") == []
    assert lint("| a | b |\n|---|---|\n| x | y |\n")[0].startswith("cites nothing")
    assert lint("- one `mc_init`\n- two\n")[0].startswith("cites nothing")
    assert lint(f"Measured [there]({PIN}).\n") == []
    assert lint("Measured [there][r].\n\n[r]: " + PIN + "\n") == []
    assert "not a commit" in lint("[x](https://github.com/o/libcuda-research/blob/main/docs/x.md) `mc_init`\n")[0]
    assert "no page of the site" in lint("[x](../../README.md) `mc_init`\n")[0]
    assert lint("[x](https://example.com)\n")[0].startswith("cites nothing")

    assert docs.site_page(docs.DOCS / "parity/status.md")
    assert docs.site_page(docs.DOCS / "reference/memory/cuMemAlloc.md")
    assert not docs.site_page(docs.DOCS / "reference/memory/cuNothing.md")
    assert not docs.site_page(docs.ROOT / "README.md")
    # Every example runs in the integration matrix, so the site shows only code that passed.
    import run_mc_tests
    cells = {c.binary for c in run_mc_tests.build_matrix(False, False)}
    for src in sorted(docs.EXAMPLES.glob("*.c")):
        assert f"example_{src.stem}" in cells, f"{src.name} has no cell in tools/run_mc_tests.py"
    assert "## copy" in docs.examples_page()
    print("PASS: docs lint")


if __name__ == "__main__":
    main()
