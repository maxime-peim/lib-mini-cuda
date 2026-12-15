# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""Generate libmc's ctypes bindings from the headers a build compiles against.

Reads libmc's public headers and the NVIDIA headers in NV_HEADERS with
libclang, and writes one Python module: the types as ctypes classes, the
enum and macro constants as clang evaluates them, and the public functions
bound to the built library.  The NVIDIA structs are the build's release's
own, so the module is generated per build rather than committed, the same
way libmc compiles against its release's headers.

Every struct's ctypes layout is checked against clang's size and field
offsets before the module is written; a mismatch fails the generation.

    gen_python_bindings.py --out libmc.py --library lib/libmc.so.0 \\
        --experimental 1 -I mc/include -I <sdk include dir> ...
"""

from __future__ import annotations

import argparse
import ctypes
import os
import subprocess
import sys
from pathlib import Path

import clang.cindex as ci

# The NVIDIA headers a caller of mcl needs to build the driver's own structs:
# the RM and UVM interfaces, and the classes and controls libmc itself uses,
# and those tools/parity.py decodes from a trace.
# A header a release does not ship is left out, and the generator says so.
NV_HEADERS = [
    "nvtypes.h",
    "nvstatus.h",
    "nvos.h",
    "nv_escape.h",
    "nv-ioctl-numbers.h",
    "nv-ioctl.h",
    "nvCpuUuid.h",
    "uvm_types.h",
    "uvm_ioctl.h",
    "uvm_linux_ioctl.h",
    "alloc/alloc_channel.h",
    "class/cl0000.h",
    "class/cl003e.h",
    "class/cl0040.h",
    "class/cl0071.h",
    "class/cl0080.h",
    "class/cl2080.h",
    "class/cl2080_notification.h",
    "class/cl503c.h",
    "class/cl50a0.h",
    "class/cl9067.h",
    "class/cl90f1.h",
    "class/cla06c.h",
    "class/cla06fsubch.h",
    "class/clb0b5sw.h",
    "class/clc36f.h",
    "class/clc561.h",
    "class/clc56f.h",
    "class/clc661.h",
    "class/clc6b5.h",
    "class/clc6c0.h",
    "class/clc7b5.h",
    "class/clc7c0.h",
    "class/clc86f.h",
    "class/clc8b5.h",
    "class/clc96f.h",
    "class/clc9c0.h",
    "class/clcab5.h",
    "class/clcbc0.h",
    "class/clcdc0.h",
    "ctrl/ctrl0080/ctrl0080gpu.h",
    "ctrl/ctrl2080/ctrl2080ce.h",
    "ctrl/ctrl2080/ctrl2080gpu.h",
    "ctrl/ctrl2080/ctrl2080gr.h",
    "ctrl/ctrl2080/ctrl2080mc.h",
    "ctrl/ctrl2080/ctrl2080perf.h",
    "ctrl/ctrl503c.h",
    "ctrl/ctrla06f/ctrla06fgpfifo.h",
    "ctrl/ctrlc36f.h",
]
# mc.h includes the topic headers; each is listed too, since the declarations
# are kept only from the headers named here.
MC_HEADERS = ["mc/mc.h", "mc/mc_types.h", "mc/mc_device.h", "mc/mc_mem.h",
              "mc/mc_mempool.h", "mc/mc_pointer.h", "mc/mc_uvm.h", "mc/mc_stream.h",
              "mc/mc_kernel.h", "mc/mc_interop.h", "mc/mcl.h"]
# Read but not included here: mcl.h includes it with the NV_LINUX it needs to
# define NV_VERSION_STRING.
NV_VIA_MC = ["nvUnixVersion.h"]
MC_EXPERIMENTAL_HEADER = "mc/mc_experimental.h"

BUILTIN = {
    ci.TypeKind.BOOL: "ctypes.c_bool",
    ci.TypeKind.CHAR_S: "ctypes.c_char",
    ci.TypeKind.CHAR_U: "ctypes.c_char",
    ci.TypeKind.SCHAR: "ctypes.c_byte",
    ci.TypeKind.UCHAR: "ctypes.c_ubyte",
    ci.TypeKind.SHORT: "ctypes.c_short",
    ci.TypeKind.USHORT: "ctypes.c_ushort",
    ci.TypeKind.INT: "ctypes.c_int",
    ci.TypeKind.UINT: "ctypes.c_uint",
    ci.TypeKind.LONG: "ctypes.c_long",
    ci.TypeKind.ULONG: "ctypes.c_ulong",
    ci.TypeKind.LONGLONG: "ctypes.c_longlong",
    ci.TypeKind.ULONGLONG: "ctypes.c_ulonglong",
    ci.TypeKind.FLOAT: "ctypes.c_float",
    ci.TypeKind.DOUBLE: "ctypes.c_double",
    ci.TypeKind.LONGDOUBLE: "ctypes.c_longdouble",
    ci.TypeKind.VOID: "None",
}
RECORDS = (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL)


class _EvalLib:
    """clang_Cursor_Evaluate, which the Python bindings do not wrap."""

    INT, FLOAT, STR = 1, 2, 4

    def __init__(self) -> None:
        lib = ci.conf.lib
        lib.clang_Cursor_Evaluate.argtypes = [ci.Cursor]
        lib.clang_Cursor_Evaluate.restype = ctypes.c_void_p
        for name, res in [("getKind", ctypes.c_int), ("isUnsignedInt", ctypes.c_uint),
                          ("getAsUnsigned", ctypes.c_ulonglong),
                          ("getAsLongLong", ctypes.c_longlong),
                          ("getAsDouble", ctypes.c_double), ("getAsStr", ctypes.c_char_p),
                          ("dispose", None)]:
            fn = getattr(lib, "clang_EvalResult_" + name)
            fn.argtypes = [ctypes.c_void_p]
            fn.restype = res
        self.lib = lib

    def value(self, cursor: ci.Cursor) -> int | float | bytes | None:
        result = self.lib.clang_Cursor_Evaluate(cursor)
        if not result:
            return None
        try:
            kind = self.lib.clang_EvalResult_getKind(result)
            if kind == self.INT:
                if self.lib.clang_EvalResult_isUnsignedInt(result):
                    return self.lib.clang_EvalResult_getAsUnsigned(result)
                return self.lib.clang_EvalResult_getAsLongLong(result)
            if kind == self.FLOAT:
                return self.lib.clang_EvalResult_getAsDouble(result)
            if kind == self.STR:
                return self.lib.clang_EvalResult_getAsStr(result)
            return None
        finally:
            self.lib.clang_EvalResult_dispose(result)


def is_anonymous_member(field: ci.Cursor) -> bool:
    """A C11 anonymous struct or union member, as in `union { int i; };`.

    Not `struct { ... } name;`, a named field of unnamed type.  libclang
    spells both fields with a made-up name, and Cursor.is_anonymous is true
    for both."""
    record = field.type.get_canonical().get_declaration()
    if record.kind not in RECORDS:
        return False
    fn = ci.conf.lib.clang_Cursor_isAnonymousRecordDecl
    fn.argtypes = [ci.Cursor]
    fn.restype = ctypes.c_uint
    return bool(fn(record))


def is_function_like(macro: ci.Cursor) -> bool:
    tokens = list(macro.get_tokens())
    return (len(tokens) > 1 and tokens[1].spelling == "("
            and tokens[1].extent.start.offset == tokens[0].extent.end.offset)


class Generator:
    def __init__(self, files: set[str], api_files: set[str]) -> None:
        self.files = files          # headers whose declarations are emitted
        self.api_files = api_files  # libmc's public headers: functions to bind
        self.names: dict[int, str] = {}   # record cursor hash -> Python class name
        self.declared: set[str] = set()   # classes declared so far
        self.laid_out: set[str] = set()   # classes whose _fields_ are written
        self.typedefs: set[str] = set()
        self.enums: set[int] = set()
        self.layouts: list[tuple[str, int, list[tuple[str, int]]]] = []
        self.types: list[str] = []
        self.constants: dict[str, str] = {}
        self.functions: list[str] = []
        self.wrappers: list[str] = []

    # ── types ────────────────────────────────────────────────────────────
    def py(self, t: ci.Type) -> str:
        kind = t.kind
        if kind in BUILTIN:
            return BUILTIN[kind]
        if kind == ci.TypeKind.ELABORATED:
            return self.py(t.get_named_type())
        if kind == ci.TypeKind.TYPEDEF:
            return self.typedef(t.get_declaration())
        if kind == ci.TypeKind.RECORD:
            return self.record(t.get_declaration())
        if kind == ci.TypeKind.ENUM:
            return self.enum(t.get_declaration())
        if kind == ci.TypeKind.POINTER:
            return self.pointer(t.get_pointee())
        if kind == ci.TypeKind.CONSTANTARRAY:
            return f"({self.py(t.get_array_element_type())} * {t.get_array_size()})"
        if kind == ci.TypeKind.INCOMPLETEARRAY:
            return f"({self.py(t.get_array_element_type())} * 0)"
        if kind in (ci.TypeKind.FUNCTIONPROTO, ci.TypeKind.FUNCTIONNOPROTO):
            args = [self.py(a) for a in t.argument_types()] if kind == ci.TypeKind.FUNCTIONPROTO else []
            return f"ctypes.CFUNCTYPE({', '.join([self.py(t.get_result())] + args)})"
        raise ValueError(f"no ctypes mapping for {t.spelling} ({kind})")

    def pointer(self, pointee: ci.Type) -> str:
        canonical = pointee.get_canonical()
        if canonical.kind == ci.TypeKind.VOID:
            return "ctypes.c_void_p"
        if canonical.kind in (ci.TypeKind.CHAR_S, ci.TypeKind.CHAR_U):
            return "ctypes.c_char_p"
        if canonical.kind in (ci.TypeKind.FUNCTIONPROTO, ci.TypeKind.FUNCTIONNOPROTO):
            return self.py(canonical)
        return f"ctypes.POINTER({self.py(pointee)})"

    def typedef(self, decl: ci.Cursor) -> str:
        name = decl.spelling
        if name in self.typedefs:
            return name
        self.typedefs.add(name)
        underlying = decl.underlying_typedef_type
        target = underlying.get_canonical() if underlying.kind == ci.TypeKind.ELABORATED else underlying
        record = target.get_declaration() if target.kind == ci.TypeKind.RECORD else None
        if record is not None and record.is_anonymous():
            # typedef struct { ... } name: the class takes the typedef's name.
            self.names[record.hash] = name
            self.record(record)
            return name
        value = self.py(underlying)
        if value != name:
            self.types.append(f"{name} = {value}")
        return name

    def record(self, decl: ci.Cursor) -> str:
        definition = decl.get_definition() or decl
        name = self.names.get(definition.hash)
        if name is None:
            prefix = "union" if decl.kind == ci.CursorKind.UNION_DECL else "struct"
            name = f"{prefix}_{decl.spelling}" if not decl.is_anonymous() else \
                f"{prefix}_anon_{len(self.names)}"
            self.names[definition.hash] = name
        if name in self.declared:
            return name
        self.declared.add(name)
        base = "Union" if decl.kind == ci.CursorKind.UNION_DECL else "Structure"
        self.types.append(f"class {name}(ctypes.{base}):\n    pass")
        if definition.is_definition():
            self.layout(definition, name)
        return name

    def layout(self, decl: ci.Cursor, name: str) -> None:
        if name in self.laid_out:
            return
        self.laid_out.add(name)
        fields, anonymous, offsets = [], [], []
        for index, field in enumerate(decl.type.get_fields()):
            ftype = self.py(field.type)  # lays out any record held by value first
            fname = field.spelling
            if is_anonymous_member(field):
                fname = f"_anon{index}"
                anonymous.append(fname)
            if field.is_bitfield():
                fields.append(f"({fname!r}, {ftype}, {field.get_bitfield_width()})")
            else:
                fields.append(f"({fname!r}, {ftype})")
                offsets.append((fname, field.get_field_offsetof() // 8))
        if anonymous:
            self.types.append(f"{name}._anonymous_ = {anonymous!r}")
        body = "".join(f"\n    {f}," for f in fields)
        self.types.append(f"{name}._fields_ = [{body}\n]")
        self.layouts.append((name, decl.type.get_size(), offsets))

    def enum(self, decl: ci.Cursor) -> str:
        if decl.hash not in self.enums:
            self.enums.add(decl.hash)
            for constant in decl.get_children():
                if constant.kind == ci.CursorKind.ENUM_CONSTANT_DECL:
                    self.constants[constant.spelling] = repr(constant.enum_value)
        return self.py(decl.enum_type)

    # ── declarations ─────────────────────────────────────────────────────
    def walk(self, tu: ci.TranslationUnit) -> list[ci.Cursor]:
        macros = []
        for cursor in tu.cursor.get_children():
            where = cursor.location.file.name if cursor.location.file else None
            if where not in self.files:
                continue
            kind = cursor.kind
            if kind == ci.CursorKind.TYPEDEF_DECL:
                self.typedef(cursor)
            elif kind in RECORDS and cursor.is_definition() and not cursor.is_anonymous():
                self.record(cursor)
            elif kind == ci.CursorKind.ENUM_DECL and cursor.is_definition():
                self.enum(cursor)
            elif kind == ci.CursorKind.FUNCTION_DECL and where in self.api_files:
                self.function(cursor)
            elif kind == ci.CursorKind.MACRO_DEFINITION:
                macros.append(cursor)
        return macros

    def function(self, decl: ci.Cursor) -> None:
        if decl.storage_class == ci.StorageClass.STATIC:
            return  # static inline helpers are not in the library
        args = []
        for arg in decl.get_arguments():
            t = arg.type
            if t.kind in (ci.TypeKind.CONSTANTARRAY, ci.TypeKind.INCOMPLETEARRAY):
                # An array parameter is a pointer to its first element.
                args.append(f"ctypes.POINTER({self.py(t.get_array_element_type())})")
            else:
                args.append(self.py(t))
        name = decl.spelling
        self.functions.append(f"{name} = _lib.{name}\n{name}.argtypes = [{', '.join(args)}]\n"
                              f"{name}.restype = {self.py(decl.result_type)}")

    def wrapper(self, macro: ci.Cursor, bound: set[str]) -> None:
        """A macro that only renames a call, as mcl_session_open does."""
        tokens = [t.spelling for t in macro.get_tokens()][1:]
        close = tokens.index(")")
        params = [p for p in tokens[1:close] if p != ","]
        body = tokens[close + 1:]
        if not body or body[0] not in bound:
            return
        for token in body:
            if token in "(),":
                continue
            if not token.isidentifier() or (token not in params and token not in bound
                                            and token not in self.constants):
                return
        call = "".join(f"{t} " if t == "," else t for t in body)
        self.wrappers.append(f"def {macro.spelling}({', '.join(params)}):\n    return {call}")


def parse(source: str, args: list[str]) -> ci.TranslationUnit:
    return ci.Index.create().parse(
        "libmc_bindings.c", args=args, unsaved_files=[("libmc_bindings.c", source)],
        options=ci.TranslationUnit.PARSE_DETAILED_PROCESSING_RECORD)


def evaluate_macros(source: str, args: list[str], macros: list[ci.Cursor],
                    taken: set[str]) -> dict[str, str]:
    """Each object-like macro's value, as the compiler sees it.

    A macro that is not an expression (a type, an attribute) fails to compile
    on its own line and is left out.  A DRF bit range "hi:lo" becomes the
    tuple (hi, lo), and string literals bytes, which clang does not evaluate
    through a variable."""
    candidates, values = [], {}
    for macro in macros:
        name = macro.spelling
        tokens = [t.spelling for t in macro.get_tokens()][1:]
        if not tokens or name in taken or name.startswith("_") or is_function_like(macro):
            continue
        if len(tokens) == 3 and tokens[1] == ":" and tokens[0].isdigit() and tokens[2].isdigit():
            values[name] = f"({tokens[0]}, {tokens[2]})"
            continue
        if all(t.startswith('"') for t in tokens):
            # String literals, which C and Python both concatenate.
            values[name] = " ".join("b" + t for t in tokens)
            continue
        candidates.append(name)
    first = source.count("\n") + 1
    probe = source + "".join(f"__auto_type __mcv_{n} = ({n});\n" for n in candidates)
    tu = parse(probe, args)
    bad = {d.location.line for d in tu.diagnostics
           if d.severity >= ci.Diagnostic.Error and d.location.file
           and d.location.file.name == "libmc_bindings.c"}
    evaluator = _EvalLib()
    for cursor in tu.cursor.get_children():
        if cursor.kind != ci.CursorKind.VAR_DECL or not cursor.spelling.startswith("__mcv_"):
            continue
        if cursor.location.line in bad or cursor.location.line < first:
            continue
        value = evaluator.value(cursor)
        if value is not None:
            values[cursor.spelling[len("__mcv_"):]] = repr(value)
    return values


# The layout check, emitted into the module as well: ctypes lays out bit fields
# differently across Python versions, so the interpreter that imports the
# module checks it again.
LAYOUT_CHECK = """
def _layout_problems():
    problems = []
    for name, (size, offsets) in _LAYOUTS.items():
        cls = globals()[name]
        if ctypes.sizeof(cls) != size:
            problems.append(f"{name}: ctypes size {ctypes.sizeof(cls)}, C size {size}")
        for field, offset in offsets:
            if getattr(cls, field).offset != offset:
                problems.append(f"{name}.{field}: ctypes offset "
                                f"{getattr(cls, field).offset}, C offset {offset}")
    return problems
"""


def layout_table(layouts: list[tuple[str, int, list[tuple[str, int]]]]) -> str:
    rows = "".join(f"\n    {name!r}: ({size}, {tuple(offsets)!r})," for name, size, offsets in layouts)
    return f"_LAYOUTS = {{{rows}\n}}" + LAYOUT_CHECK


def check_layouts(types: str, layouts: list[tuple[str, int, list[tuple[str, int]]]]) -> list[str]:
    namespace: dict[str, object] = {"ctypes": ctypes}
    exec(types + "\n" + layout_table(layouts), namespace)
    return namespace["_layout_problems"]()


def resolve(header: str, include_dirs: list[str]) -> str | None:
    for directory in include_dirs:
        path = Path(directory) / header
        if path.is_file():
            return str(path)
    return None


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--library", required=True, help="the built libmc to load")
    ap.add_argument("--experimental", type=int, choices=(0, 1), required=True)
    ap.add_argument("--cc", default="cc",
                    help="the build's C compiler, whose builtin headers (stddef.h, "
                         "stdbool.h) the libclang wheel does not ship")
    ap.add_argument("-I", dest="include_dirs", action="append", required=True)
    args = ap.parse_args(argv)

    mc_headers = MC_HEADERS + ([MC_EXPERIMENTAL_HEADER] if args.experimental else [])
    nv_headers = []
    for header in NV_HEADERS:
        if resolve(header, args.include_dirs):
            nv_headers.append(header)
        else:
            print(f"note: {header} is not in this release; left out", file=sys.stderr)
    files = {resolve(h, args.include_dirs) for h in nv_headers + mc_headers + NV_VIA_MC}
    api_files = {resolve(h, args.include_dirs) for h in mc_headers}

    source = ("#define MCL_ENABLE_UNSTABLE_API 1\n"
              f"#define MC_ENABLE_EXPERIMENTAL {args.experimental}\n"
              + "".join(f"#include <{h}>\n" for h in nv_headers + mc_headers))
    builtin = subprocess.run([args.cc, "-print-file-name=include"], check=True,
                             capture_output=True, text=True).stdout.strip()
    clang_args = (["-x", "c", "-std=gnu11", "-isystem", builtin]
                  + [f"-I{d}" for d in args.include_dirs])
    tu = parse(source, clang_args)
    errors = [d for d in tu.diagnostics if d.severity >= ci.Diagnostic.Error]
    if errors:
        for d in errors:
            print(f"error: {d.location.file}:{d.location.line}: {d.spelling}", file=sys.stderr)
        return 1

    gen = Generator(files, api_files)
    macros = gen.walk(tu)
    types = "\n\n".join(gen.types)
    problems = check_layouts(types, gen.layouts)
    if problems:
        print("ctypes layouts differ from C:\n  " + "\n  ".join(problems), file=sys.stderr)
        return 1

    taken = gen.typedefs | gen.declared | {f.split(" ", 1)[0] for f in gen.functions}
    for name, value in evaluate_macros(source, clang_args, macros, taken).items():
        gen.constants.setdefault(name, value)
    bound = {f.split(" ", 1)[0] for f in gen.functions}
    for macro in macros:
        if macro.location.file.name in api_files and is_function_like(macro):
            gen.wrapper(macro, bound)

    release = gen.constants.get("NV_VERSION_STRING", "None")
    header = f'''# Generated by tools/gen_python_bindings.py: do not edit.
"""libmc's public API and the NVIDIA {release} driver structs, as ctypes.

Generated for one libmc build, from its public headers and the NVIDIA headers
it compiled against.  The structs are that release's own, and libmc refuses a
caller whose headers are another release's: mcl_session_open and the other
version-checked entry points pass NV_VERSION_STRING for you.  The library is
{args.library}; set LIBMC_LIBRARY to load another build of the same release.
"""

import ctypes
import os

_lib = ctypes.CDLL(os.environ.get("LIBMC_LIBRARY", {args.library!r}))
'''
    parts = [header, "# ── types ──", types, "# ── constants ──",
             "\n".join(f"{k} = {v}" for k, v in gen.constants.items()),
             "# ── functions ──", "\n\n".join(gen.functions),
             "# ── the header macros that call a function ──", "\n\n\n".join(gen.wrappers),
             "# ── the C layouts, checked on import ──", layout_table(gen.layouts),
             "if _layout_problems():\n"
             "    raise ImportError(\"ctypes lays out these structs differently from C on this \"\n"
             "                      \"Python:\\n  \" + \"\\n  \".join(_layout_problems()))"]
    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.out.with_suffix(".tmp")
    tmp.write_text("\n\n".join(parts) + "\n")
    os.replace(tmp, args.out)
    print(f"wrote {args.out}: {len(gen.layouts)} structs, {len(gen.constants)} constants, "
          f"{len(gen.functions)} functions")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
