# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""Both tiers of libmc from Python, on a GPU (a run_mc_tests.py cell).

The stable tier copies a buffer to the GPU and back; the raw tier adopts the
context's RM client, asks the GPU for its name, allocates and frees vidmem,
then opens a session of its own and allocates a device in it.  Passing means
the generated structs carried real RM requests.

    sudo PYTHONPATH=build/python python3 tests/python/mc_python_demo.py [--device N]
"""

import argparse
import ctypes
import os
import sys

import libmc as m


def check(ok: bool, what: str) -> None:
    if not ok:
        print(f"FAIL: {what}")
        sys.exit(1)


def alloc(name: str, fn, ctx, n: int) -> ctypes.c_void_p:
    """Call an mc_malloc_* that reports a status and returns its pointer through an out parameter."""
    ptr = ctypes.c_void_p()
    check(fn(ctx, n, ctypes.byref(ptr)) == m.MC_OK, name)
    return ptr


def roundtrip(ctx) -> None:
    n = 1 << 20
    src = alloc("mc_malloc_host", m.mc_malloc_host, ctx, n)
    back = alloc("mc_malloc_host", m.mc_malloc_host, ctx, n)
    dev = alloc("mc_malloc_device", m.mc_malloc_device, ctx, n)
    pattern = bytes(range(256)) * (n // 256)
    ctypes.memmove(src.value, pattern, n)
    ctypes.memset(back.value, 0, n)
    check(m.mc_memcpy(ctx, dev, src, n) == m.MC_OK, "H2D mc_memcpy")
    check(m.mc_memcpy(ctx, back, dev, n) == m.MC_OK, "D2H mc_memcpy")
    check(ctypes.string_at(back.value, n) == pattern, "round trip contents")
    print(f"mc_memcpy round trip: {n} bytes")
    for p in (src, back, dev):
        m.mc_free(ctx, p)


def interop_rm_handle(ctx, which) -> int:
    """An RM handle the context lends, or 0 for one it does not have."""
    h = ctypes.c_uint32(0)
    check(m.mc_interop_rm_handle(ctx, which, ctypes.byref(h)) == m.MC_OK, "mc_interop_rm_handle")
    return h.value


def interop_fd(ctx, which) -> int:
    """A descriptor the context lends, or -1 for one it does not have."""
    fd = ctypes.c_int(-1)
    check(m.mc_interop_fd(ctx, which, ctypes.byref(fd)) == m.MC_OK, "mc_interop_fd")
    return fd.value


def adopted(ctx) -> None:
    client = interop_rm_handle(ctx, m.MC_INTEROP_RM_CLIENT)
    device = interop_rm_handle(ctx, m.MC_INTEROP_RM_DEVICE)
    subdev = interop_rm_handle(ctx, m.MC_INTEROP_RM_SUBDEVICE)
    s = ctypes.POINTER(m.mcl_session_t)()
    st = m.mcl_session_adopt(interop_fd(ctx, m.MC_INTEROP_FD_CTL), client, ctypes.byref(s))
    check(st == m.NV_OK, f"mcl_session_adopt 0x{st:x}")

    name = m.NV2080_CTRL_GPU_GET_NAME_STRING_PARAMS(
        gpuNameStringFlags=m.NV2080_CTRL_GPU_GET_NAME_STRING_FLAGS_TYPE_ASCII)
    st = m.mcl_rm_control(s, subdev, m.NV2080_CTRL_CMD_GPU_GET_NAME_STRING, ctypes.byref(name),
                          ctypes.sizeof(name))
    check(st == m.NV_OK, f"GET_NAME_STRING 0x{st:x}")
    print(f"adopted client 0x{client:x}: GPU \"{bytes(name.gpuNameString.ascii).rstrip(b'\0').decode()}\"")

    # DRF_DEF(OS32, _ATTR, _LOCATION, _VIDMEM): a bit range is (hi, lo).
    mp = m.NV_MEMORY_ALLOCATION_PARAMS(owner=client, type=m.NVOS32_TYPE_IMAGE, size=2 << 20)
    mp.attr = (m.NVOS32_ATTR_LOCATION_VIDMEM << m.NVOS32_ATTR_LOCATION[1]
               | m.NVOS32_ATTR_PHYSICALITY_ALLOW_NONCONTIGUOUS << m.NVOS32_ATTR_PHYSICALITY[1])
    h = m.NvHandle(0)
    st = m.mcl_rm_alloc(s, device, m.NV01_MEMORY_LOCAL_USER, ctypes.byref(mp), ctypes.byref(h))
    check(st == m.NV_OK and h.value not in (0, client, device, subdev), f"vidmem alloc 0x{st:x}")
    print(f"vidmem in the context's client: handle 0x{h.value:x}")
    check(m.mcl_rm_free(s, device, h) == m.NV_OK, "vidmem free")
    m.mcl_session_close(s)


def own_session(index: int) -> None:
    dev_fd = os.open(f"/dev/nvidia{index}", os.O_RDWR | os.O_CLOEXEC)
    s = ctypes.POINTER(m.mcl_session_t)()
    try:
        st = m.mcl_session_open(ctypes.byref(s))
        check(st == m.NV_OK, f"mcl_session_open 0x{st:x}")
        client = m.mcl_session_client(s)
        ap = m.NV0080_ALLOC_PARAMETERS(deviceId=index)
        h = m.NvHandle(0)
        st = m.mcl_rm_alloc(s, client, m.NV01_DEVICE_0, ctypes.byref(ap), ctypes.byref(h))
        check(st == m.NV_OK, f"NV01_DEVICE_0 alloc 0x{st:x}")
        print(f"own session: client 0x{client:x}, device 0x{h.value:x}")
        check(m.mcl_rm_free(s, client, h) == m.NV_OK, "device free")
    finally:
        m.mcl_session_close(s)
        os.close(dev_fd)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--device", type=int, default=0)
    index = ap.parse_args().device

    ctx = ctypes.POINTER(m.mc_ctx_t)()
    params = m.mc_init_params_t(size=ctypes.sizeof(m.mc_init_params_t), features=m.MC_FEATURES_BASIC,
                                device=index)
    check(m.mc_init_ex(ctypes.byref(ctx), ctypes.byref(params)) == m.MC_OK, "mc_init_ex")
    try:
        roundtrip(ctx)
        adopted(ctx)
    finally:
        m.mc_fini(ctx)
    own_session(index)
    print("PASS")


if __name__ == "__main__":
    main()
