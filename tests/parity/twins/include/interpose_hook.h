/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * interpose_hook.h — the tracer's mmap and munmap, which every twin links,
 * let a twin stand in for the probes that interpose those calls in
 * libcuda-research ("parity: interposes").  A twin sets the hooks; the tracer
 * still records each call.
 *
 *   parity_mmap_hook    called instead of libc's mmap when set; `real` is
 *                       libc's, for the hook to place the mapping itself
 *   parity_munmap_seen  called after each munmap that succeeded
 */
#ifndef MC_INTERPOSE_HOOK_H
#define MC_INTERPOSE_HOOK_H

#include <stddef.h>
#include <sys/types.h>

typedef void *parity_mmap_fn(void *addr, size_t length, int prot, int flags, int fd, off_t offset);

extern void *(*parity_mmap_hook)(void *addr, size_t length, int prot, int flags, int fd,
                                 off_t offset, parity_mmap_fn *real);
extern void (*parity_munmap_seen)(void *addr, size_t length);

#endif /* MC_INTERPOSE_HOOK_H */
