/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * fault.cu — kernels that fault the GPU on purpose, one way each.  The
 * build compiles it for each enabled architecture (nvcc -cubin -O1) into the
 * generated fault_cubins.h (tests/CMakeLists.txt), so a twin makes no nvcc
 * call of its own and loads its GPU's cubin:
 *
 *   store      — a store through a pointer that maps nothing: an MMU fault.
 *   trap       — __trap(): a graphics exception.
 *   misaligned — a 4-byte load from an odd address.
 */

extern "C" __global__ void store(unsigned *bad) {
    *bad = 1;
}

extern "C" __global__ void trap(void) {
    __trap();
}

extern "C" __global__ void misaligned(char *p, unsigned *out) {
    *out = *(unsigned *)(p + 1);
}
