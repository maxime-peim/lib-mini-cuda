# SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
# SPDX-License-Identifier: MIT
"""Host test of the generated bindings (the python-bindings test).

Calls libmc through the generated module the way a Python consumer does,
without a GPU: the release check, adopting a session, and the ioctl hook.

    test_bindings.py <expected NVIDIA release>
"""

import ctypes
import os
import sys

import libmc as m


def main(release: str) -> None:
    assert m.NV_VERSION_STRING == release.encode(), m.NV_VERSION_STRING

    # Adopting borrows the fd and client and issues nothing to the driver.
    s = ctypes.POINTER(m.mcl_session_t)()
    assert m.mcl_session_adopt(7, 0xC1D00001, ctypes.byref(s)) == m.NV_OK
    assert m.mcl_session_ctl_fd(s) == 7
    assert m.mcl_session_client(s) == 0xC1D00001
    m.mcl_session_close(s)

    # Structs from another release's headers are refused.
    other = ctypes.POINTER(m.mcl_session_t)()
    st = m.mcl_session_adopt_v(b"0.0.0", 7, 0xC1D00001, ctypes.byref(other))
    assert st == m.NV_ERR_NOT_SUPPORTED, hex(st)

    # The hook sees both phases, and an edit before the syscall reaches the
    # caller's struct.  /dev/null answers every ioctl with ENOTTY.
    calls = []

    def hook(user, phase, fd, request, arg, result):
        calls.append((phase, request, result))
        if phase == m.MCL_IOCTL_PRE:
            ctypes.cast(arg, ctypes.POINTER(ctypes.c_uint32))[0] = 0xDEADBEEF

    callback = m.mcl_ioctl_hook_t(hook)
    m.mcl_set_ioctl_hook(callback, None)
    fd = os.open("/dev/null", os.O_RDONLY)
    try:
        value = ctypes.c_uint32(0)
        assert m.mcl_ioctl(fd, 0x1234, ctypes.byref(value)) == -1
    finally:
        os.close(fd)
        m.mcl_set_ioctl_hook(m.mcl_ioctl_hook_t(), None)
    assert value.value == 0xDEADBEEF, hex(value.value)
    assert calls == [(m.MCL_IOCTL_PRE, 0x1234, 0), (m.MCL_IOCTL_POST, 0x1234, -1)], calls

    print("PASS")


if __name__ == "__main__":
    main(sys.argv[1])
