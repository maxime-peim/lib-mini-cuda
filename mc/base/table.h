/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * base/table.h — growth and search for the context's arrays of records:
 * the allocation table, the device windows and the device blocks.  A record
 * is free when its owner says so; a free record is reused before the array
 * grows.
 */
#ifndef MC_BASE_TABLE_H
#define MC_BASE_TABLE_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* Grow `table`, *cap records of `elem` bytes, to twice its size (`first`
 * records the first time), zero the new records, and return it; *cap is
 * updated.  Returns nullptr, leaving the table and *cap as they were, when it
 * cannot grow.  Records move, so pointers into the table are stale afterwards. */
static inline void *mc__table_grow(void *table, int *cap, size_t elem, int first) {
    int grown_cap = *cap == 0 ? first : 2 * *cap;
    char *grown = realloc(table, (size_t)grown_cap * elem);

    if (grown == nullptr) {
        return nullptr;
    }

    memset(grown + (size_t)*cap * elem, 0, (size_t)(grown_cap - *cap) * elem);
    *cap = grown_cap;
    return grown;
}

/* The index of the first of the `len` records of `table` (`elem` bytes each)
 * for which `is_free` holds, or -1 when none does.  The caller appends a new
 * record, growing the table first, when this returns -1. */
static inline int mc__table_find_free(const void *table, int len, size_t elem,
                                      bool (*is_free)(const void *record)) {
    for (int i = 0; i < len; i++) {
        if (is_free((const char *)table + (size_t)i * elem)) {
            return i;
        }
    }

    return -1;
}

#endif /* MC_BASE_TABLE_H */
