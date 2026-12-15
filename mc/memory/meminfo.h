/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/meminfo.h — the dmem cgroup walk behind mc_mem_get_info,
 * implemented by memory/meminfo.c.
 */
#ifndef MC_MEMORY_MEMINFO_H
#define MC_MEMORY_MEMINFO_H

#include <nvtypes.h>

#include <stddef.h>

/* The tightest dmem limit on `region` over the cgroup `cg` and every ancestor
 * of it, under the cgroup2 mount `root`.  `cg` is a path as /proc/self/cgroup
 * gives it ("/user.slice/x.scope").  *out_max is the smallest dmem.max and
 * *out_avail the smallest dmem.max - dmem.current, both in bytes.  Returns
 * false, leaving both alone, when no level limits the region. */
bool mc__dmem_limit(const char *root, const char *cg, const char *region, NvU64 *out_max,
                    NvU64 *out_avail);

#endif /* MC_MEMORY_MEMINFO_H */
