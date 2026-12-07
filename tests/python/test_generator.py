# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""Test of tools/gen_python_bindings.py on a fixture header (python-generator).

Covers what the real headers may not contain at a given release: a C11
anonymous member, a named field of unnamed type, a bit field, and the macro
forms the generator copies rather than evaluates.  Runs under the pinned
libclang:

    uv run --no-project --with libclang==<version> python test_generator.py
"""

import ctypes
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import gen_python_bindings as g  # noqa: E402

FIXTURE = """
struct probe {
    int tag;
    union { int i; float f; };
    struct { char a, b; } named;
};
struct flags { unsigned lo : 3, hi : 5; };
/* C packs `bits` into c's unit; ctypes before 3.14 starts a new one. */
struct shared { char c; unsigned bits : 4; };
#define PROBE_RANGE 31:2
#define PROBE_STRING "abc" "def"
#define PROBE_SHIFT (1u << 31)
#define PROBE_NOT_A_VALUE unsigned int
"""


def main() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        header = Path(tmp) / "probe.h"
        header.write_text(FIXTURE)
        source = '#include "probe.h"\n'
        args = ["-x", "c", f"-I{tmp}"]
        gen = g.Generator({str(header)}, set())
        macros = gen.walk(g.parse(source, args))
        values = g.evaluate_macros(source, args, macros, set())

    types = "\n\n".join(gen.types)
    namespace = {"ctypes": ctypes}
    exec(types, namespace)
    probe = namespace["struct_probe"]
    assert ctypes.sizeof(probe) == 12, ctypes.sizeof(probe)
    p = probe()
    p.i = 5
    assert (probe.i.offset, probe.f.offset, probe.named.offset) == (4, 4, 8)
    p.named.b = b"x"
    assert (p.i, p.named.b) == (5, b"x")
    f = namespace["struct_flags"]()
    f.hi = 31
    assert (ctypes.sizeof(f), f.hi, f.lo) == (4, 31, 0)

    # The check reports exactly the structs this Python lays out differently.
    problems = g.check_layouts(types, gen.layouts)
    expected = [] if ctypes.sizeof(namespace["struct_shared"]) == 4 else \
        [f"struct_shared: ctypes size {ctypes.sizeof(namespace['struct_shared'])}, C size 4"]
    assert problems == expected, problems

    assert values == {"PROBE_RANGE": "(31, 2)", "PROBE_STRING": "b\"abc\" b\"def\"",
                      "PROBE_SHIFT": "2147483648"}, values
    print("PASS")


if __name__ == "__main__":
    main()
