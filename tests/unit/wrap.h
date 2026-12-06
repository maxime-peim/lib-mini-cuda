/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * wrap.h — the libc entry points a unit test may interpose.  The linker's
 * --wrap=<name> (tests/CMakeLists.txt) sends the library's calls to
 * __wrap_<name>; a test that wraps one defines it.
 */
#ifndef MC_WRAP_H
#define MC_WRAP_H

int __wrap_ioctl(int fd, unsigned long request, ...);
int __wrap_open(const char *path, int flags, ...);
int __wrap_close(int fd);

#endif /* MC_WRAP_H */
