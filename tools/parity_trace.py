# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""parity_trace — a parity twin's trace (tests/parity/twins/tracer.c) as the lines
libcuda's calls are kept as (tests/parity/baselines/<board>/<family>/<probe>.libcuda).

    <call> <target> <status> [<name>=<value> ...]

  call    `rm:<escape>`, `uvm:<request>`, mmap or munmap
  target  the class or control command; for a mapping the device, `anon`, or
          a trim (`trim-head`, `trim-tail`); `-` for none
  status  the NV_STATUS, an errno name, or `-` for none
  words   a mapping's length and prot, unless it is a trim; otherwise the
          behaviour words: flags, attr, attr2, size, length, limit, alignment

All numbers are hex.  Two sections do the same thing when their lines are
equal, which is what libcuda-research's `parity diff` compares: the call, its
class or command and status, and the behaviour words of the struct fields in
COMPARED.  Only the section's own thread counts.

The libcuda lines come from libcuda-research's `parity export`, whose decoder
reads only some fields of each struct; COMPARED lists the ones that reach a
line, so the two sides read the same fields.  Struct layouts come from the
build's Python bindings (tools/gen_python_bindings.py), which are the driver
release's own.
"""

from __future__ import annotations

import ctypes
import errno
import importlib.util
from dataclasses import dataclass
from pathlib import Path

# The fields of each struct that reach a line: the status, the class or
# command, and the behaviour words (libcuda-research decode.py and layouts.c).
COMPARED: dict[str, tuple[str, ...]] = {
    "NVOS00_PARAMETERS": ("status",),
    "NVOS02_PARAMETERS": ("hClass", "flags", "limit", "status"),
    "NVOS21_PARAMETERS": ("hClass", "status"),
    "NVOS33_PARAMETERS": ("length", "status", "flags"),
    "NVOS34_PARAMETERS": ("status", "flags"),
    "NVOS46_PARAMETERS": ("length", "flags", "status"),
    "NVOS47_PARAMETERS": ("flags", "size", "status"),
    "NVOS54_PARAMETERS": ("cmd", "flags", "status"),
    "NVOS55_PARAMETERS": ("flags", "status"),
    "NVOS64_PARAMETERS": ("hClass", "flags", "status"),
    "nv_ioctl_export_to_dma_buf_fd_t": ("status",),
    "NV_MEMORY_ALLOCATION_PARAMS": ("flags", "attr", "attr2", "size", "alignment", "limit"),
    "NV_CHANNEL_ALLOC_PARAMS": ("flags",),
    "NV_CTXSHARE_ALLOCATION_PARAMETERS": ("flags",),
    "NV_VASPACE_ALLOCATION_PARAMETERS": ("flags",),
    "NV503C_ALLOC_PARAMETERS": ("flags",),
    "NV2080_CTRL_GR_SET_CTXSW_PREEMPTION_MODE_PARAMS": ("flags",),
    "NV2080_CTRL_PERF_BOOST_PARAMS": ("flags",),
    "NV503C_CTRL_REGISTER_VIDMEM_PARAMS": ("size",),
    "UVM_ALLOC_SEMAPHORE_POOL_PARAMS": ("length", "rmStatus"),
    "UVM_CREATE_EXTERNAL_RANGE_PARAMS": ("length", "rmStatus"),
    "UVM_DISABLE_PEER_ACCESS_PARAMS": ("rmStatus",),
    "UVM_DISABLE_READ_DUPLICATION_PARAMS": ("rmStatus",),
    "UVM_DISCARD_PARAMS": ("length", "flags", "rmStatus"),
    "UVM_ENABLE_PEER_ACCESS_PARAMS": ("rmStatus",),
    "UVM_ENABLE_READ_DUPLICATION_PARAMS": ("length", "rmStatus"),
    "UVM_FREE_PARAMS": ("rmStatus",),
    "UVM_INITIALIZE_PARAMS": ("flags", "rmStatus"),
    "UVM_MAP_EXTERNAL_ALLOCATION_PARAMS": ("length", "rmStatus"),
    "UVM_MIGRATE_PARAMS": ("length", "flags", "rmStatus"),
    "UVM_MM_INITIALIZE_PARAMS": ("rmStatus",),
    "UVM_PAGEABLE_MEM_ACCESS_ON_GPU_PARAMS": ("rmStatus",),
    "UVM_PAGEABLE_MEM_ACCESS_PARAMS": ("rmStatus",),
    "UVM_REGISTER_CHANNEL_PARAMS": ("length", "rmStatus"),
    "UVM_REGISTER_GPU_PARAMS": ("rmStatus",),
    "UVM_REGISTER_GPU_VASPACE_PARAMS": ("rmStatus",),
    "UVM_SET_ACCESSED_BY_PARAMS": ("length", "rmStatus"),
    "UVM_SET_PREFERRED_LOCATION_PARAMS": ("length", "rmStatus"),
    "UVM_UNMAP_EXTERNAL_PARAMS": ("length", "rmStatus"),
    "UVM_UNREGISTER_CHANNEL_PARAMS": ("rmStatus",),
    "UVM_UNREGISTER_GPU_PARAMS": ("rmStatus",),
    "UVM_UNREGISTER_GPU_VASPACE_PARAMS": ("rmStatus",),
    "UVM_UNSET_ACCESSED_BY_PARAMS": ("length", "rmStatus"),
    "UVM_UNSET_PREFERRED_LOCATION_PARAMS": ("length", "rmStatus"),
    "UVM_VALIDATE_VA_RANGE_PARAMS": ("length", "rmStatus"),
}

# The struct of each RM escape's argument; RM_ALLOC's two forms are told apart
# by size, and RM_ALLOC_MEMORY's and RM_MAP_MEMORY's struct is a prefix of it.
ESCAPES: dict[str, tuple[str, ...]] = {
    "NV_ESC_RM_ALLOC": ("NVOS21_PARAMETERS", "NVOS64_PARAMETERS"),
    "NV_ESC_RM_ALLOC_MEMORY": ("NVOS02_PARAMETERS",),
    "NV_ESC_RM_CONTROL": ("NVOS54_PARAMETERS",),
    "NV_ESC_RM_FREE": ("NVOS00_PARAMETERS",),
    "NV_ESC_RM_DUP_OBJECT": ("NVOS55_PARAMETERS",),
    "NV_ESC_RM_MAP_MEMORY": ("NVOS33_PARAMETERS",),
    "NV_ESC_RM_UNMAP_MEMORY": ("NVOS34_PARAMETERS",),
    "NV_ESC_RM_MAP_MEMORY_DMA": ("NVOS46_PARAMETERS",),
    "NV_ESC_RM_UNMAP_MEMORY_DMA": ("NVOS47_PARAMETERS",),
    "NV_ESC_EXPORT_TO_DMABUF_FD": ("nv_ioctl_export_to_dma_buf_fd_t",),
}

# The parameters behind RM_ALLOC's and RM_CONTROL's struct whose words reach
# a line, by class or command.
PARAMS: dict[str, str] = {
    "NV01_MEMORY_SYSTEM": "NV_MEMORY_ALLOCATION_PARAMS",
    "NV01_MEMORY_LOCAL_USER": "NV_MEMORY_ALLOCATION_PARAMS",
    "NV50_MEMORY_VIRTUAL": "NV_MEMORY_ALLOCATION_PARAMS",
    "FERMI_CONTEXT_SHARE_A": "NV_CTXSHARE_ALLOCATION_PARAMETERS",
    "AMPERE_CHANNEL_GPFIFO_A": "NV_CHANNEL_ALLOC_PARAMS",
    "HOPPER_CHANNEL_GPFIFO_A": "NV_CHANNEL_ALLOC_PARAMS",
    "BLACKWELL_CHANNEL_GPFIFO_A": "NV_CHANNEL_ALLOC_PARAMS",
    "NV50_THIRD_PARTY_P2P": "NV503C_ALLOC_PARAMETERS",
    "FERMI_VASPACE_A": "NV_VASPACE_ALLOCATION_PARAMETERS",
    "NV2080_CTRL_CMD_GR_SET_CTXSW_PREEMPTION_MODE": "NV2080_CTRL_GR_SET_CTXSW_PREEMPTION_MODE_PARAMS",
    "NV2080_CTRL_CMD_PERF_BOOST": "NV2080_CTRL_PERF_BOOST_PARAMS",
    "NV503C_CTRL_CMD_REGISTER_VIDMEM": "NV503C_CTRL_REGISTER_VIDMEM_PARAMS",
}

STATUS = ("status", "rmStatus")
TARGET = ("hClass", "cmd")


@dataclass(frozen=True)
class Layout:
    name: str
    size: int
    fields: tuple[tuple[str, int, int], ...]  # (name, offset, size) of the COMPARED fields


class Decoder:
    """The release's structs, from its bindings module."""

    def __init__(self, bindings: Path) -> None:
        spec = importlib.util.spec_from_file_location("libmc_bindings", bindings)
        assert spec is not None and spec.loader is not None
        self.mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.mod)
        self.escapes = {self._const(e): tuple(self._layout(s) for s in structs)
                        for e, structs in ESCAPES.items() if self._const(e) is not None}
        self.params = {self._const(c): self._layout(s) for c, s in PARAMS.items() if self._const(c) is not None}
        self.uvm = {self._const(s[: -len("_PARAMS")]): self._layout(s)
                    for s in COMPARED if s.startswith("UVM_") and self._const(s[: -len("_PARAMS")]) is not None}

    def _const(self, name: str) -> int | None:
        value = getattr(self.mod, name, None)
        return value if isinstance(value, int) else None

    def _layout(self, name: str) -> Layout | None:
        cls = getattr(self.mod, name, None)
        if cls is None:
            return None
        fields = tuple((f, getattr(cls, f).offset, getattr(cls, f).size) for f in COMPARED[name] if hasattr(cls, f))
        return Layout(name, ctypes.sizeof(cls), fields)

    def line(self, path: str, request: int, rc: int, err: int, arg: bytes, params: bytes) -> str:
        """One ioctl's line."""
        if "uvm" in path:
            return self._line(f"uvm:0x{request:x}", self.uvm.get(request), rc, err, arg, b"", None)
        nr = request & 0xFF
        candidates = [c for c in self.escapes.get(nr, ()) if c is not None]
        exact = [c for c in candidates if c.size == len(arg)]
        fitting = [c for c in candidates if c.size <= len(arg)]
        layout = (exact or fitting or [None])[0]
        return self._line(f"rm:0x{nr:x}", layout, rc, err, arg, params, self.params)

    def _line(self, call: str, layout: Layout | None, rc: int, err: int, arg: bytes, params: bytes,
              by_target: dict[int | None, Layout | None] | None) -> str:
        failed = errno.errorcode.get(err, f"errno {err}") if rc < 0 else ""
        if layout is None or not arg:
            return f"{call} - {failed or '-'}"
        raw = _unpack(layout, arg)
        target = next((raw[f] for f in TARGET if f in raw), -1)
        status = failed or f"0x{next((raw[f] for f in STATUS if f in raw), 0):x}"
        words = {f: v for f, v in raw.items() if f not in STATUS + TARGET}
        params_layout = by_target.get(target) if by_target is not None and target >= 0 else None
        if params_layout is not None and params:
            words.update({f: v for f, v in _unpack(params_layout, params).items() if v != 0})
        rendered = "".join(f" {f}=0x{v:x}" for f, v in sorted(words.items()))
        return f"{call} {f'0x{target:x}' if target >= 0 else '-'} {status}{rendered}"


def _unpack(layout: Layout, data: bytes) -> dict[str, int]:
    return {name: int.from_bytes(data[off : off + size], "little")
            for name, off, size in layout.fields if off + size <= len(data) and size <= 8}


@dataclass(frozen=True)
class Section:
    label: str
    tid: int
    begin_ns: int
    end_ns: int


def sections(trace: str, decoder: Decoder) -> dict[str, list[str]]:
    """Each section's lines, by label; a label marked twice keeps its last."""
    ops: list[tuple[int, int, str]] = []  # (ns, tid, line)
    marks: dict[tuple[str, int], int] = {}
    found: list[Section] = []
    reserved: dict[int, tuple[int, int]] = {}  # tid -> what remains of its last mmap
    for record in trace.splitlines():
        kind, ns, tid, *rest = record.split(" ")
        ns, tid = int(ns), int(tid)
        if kind == "mark":
            phase, label = rest
            if phase == "begin":
                marks[(label, tid)] = ns
            elif (label, tid) in marks:
                found.append(Section(label, tid, marks.pop((label, tid)), ns))
        elif kind == "ioctl":
            path, request, rc, err, arg, params = rest
            ops.append((ns, tid, decoder.line(path, int(request, 16), int(rc), int(err), _bytes(arg), _bytes(params))))
        elif kind == "mmap":
            device, addr, length, prot, _ = rest
            reserved[tid] = (int(addr, 16), int(addr, 16) + int(length, 16))
            ops.append((ns, tid, f"mmap {device.removeprefix('/dev/')} - length={length} prot={prot}"))
        elif kind == "munmap":
            _, addr, length = rest
            ops.append((ns, tid, _munmap(reserved, tid, int(addr, 16), int(length, 16))))
    return {s.label: [line for ns, tid, line in ops if s.begin_ns <= ns <= s.end_ns and tid == s.tid]
            for s in found}


def _munmap(reserved: dict[int, tuple[int, int]], tid: int, addr: int, length: int) -> str:
    """A cut from either end of the thread's last mapping is a trim: how much it
    cuts depends on where the kernel placed it, only which end is behaviour."""
    plain = f"munmap - - length=0x{length:x}"
    if tid not in reserved:
        return plain
    lo, hi = reserved[tid]
    end = addr + length
    if end <= lo or addr >= hi:
        return plain
    if addr <= lo and end >= hi:
        del reserved[tid]
        return plain
    if addr == lo:
        reserved[tid] = (end, hi)
        return "munmap trim-head -"
    if end == hi:
        reserved[tid] = (lo, addr)
        return "munmap trim-tail -"
    del reserved[tid]
    return plain


def _bytes(text: str) -> bytes:
    return b"" if text == "-" else bytes.fromhex(text)
