/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * parity.h — what a parity twin prints and marks, for tools/parity.py.
 *
 * PARITY_SECTION(label) brackets the calls whose driver work is compared
 * with libcuda's section of the same label; the tracer (tracer.c) records
 * the marks.  PARITY_RESULT prints one result, `= <label>: <value>`, spelled
 * as libcuda's probe spells it, statuses as CUDA error names
 * (parity_mc_status).
 */
#ifndef MC_PARITY_H
#define MC_PARITY_H

#include <stdio.h>
#include <stdlib.h>

/* Records a section's begin or end (tracer.c). */
void parity_mark(const char *phase, const char *label);

#define PARITY_SECTION(label)                                                                      \
    for (int parity_once_ = (parity_mark("begin", (label)), 1); parity_once_;                      \
         parity_once_ = 0, parity_mark("end", (label)))

#define PARITY_CHECK(cond)                                                                         \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);               \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define PARITY_RESULT(label, fmt, ...) printf("= %s: " fmt "\n", (label)__VA_OPT__(, ) __VA_ARGS__)

#endif /* MC_PARITY_H */
