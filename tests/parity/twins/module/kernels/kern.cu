/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * kern.cu — the kernels the module twins load, the research probes' own.
 * The build compiles it for each enabled architecture (nvcc -cubin -O1) into
 * the generated kern_cubins.h (tests/CMakeLists.txt), so a twin makes no nvcc
 * call of its own and loads its GPU's cubin.
 *
 *   fill   — one store per thread; the ordinary launch.
 *   spill  — a 1 KiB per-thread array indexed at run time, so the compiler
 *            keeps it in local memory (LOCAL_SIZE_BYTES = 1024).
 */

extern "C" __global__ void fill(int *p, int v) {
    p[blockIdx.x * blockDim.x + threadIdx.x] = v;
}

extern "C" __global__ void spill(int *p, int n) {
    int a[256];
    for (int i = 0; i < 256; i++) {
        a[i] = i * n;
    }
    p[blockIdx.x * blockDim.x + threadIdx.x] = a[threadIdx.x & 255];
}
