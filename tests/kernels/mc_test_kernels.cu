// SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
// SPDX-License-Identifier: MIT
//
// Kernels mc_kernel_demo loads as a cubin.  Each exercises one part of a
// launch: vec_add the grid and block dimensions and pointer parameters,
// block_sum static and dynamic shared memory and barriers, add_one a deep
// queue, uses_local the refusal of local memory.

extern "C" __global__ void vec_add(const float *a, const float *b, float *c, int n) {
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n)
        c[i] = a[i] + b[i];
}

// Sums each block's slice; dyn[] is dynamic shared memory, written with the
// grid width so the result also checks gridDim.
extern "C" __global__ void block_sum(const unsigned *in, unsigned *out) {
    extern __shared__ unsigned dyn[];
    __shared__ unsigned st[256];
    unsigned t = threadIdx.x;

    st[t] = in[blockIdx.x * blockDim.x + t];
    dyn[t] = gridDim.x;
    __syncthreads();
    for (unsigned s = blockDim.x / 2; s > 0; s >>= 1) {
        if (t < s)
            st[t] += st[t + s];
        __syncthreads();
    }
    if (t == 0)
        out[blockIdx.x] = st[0] + dyn[blockDim.x - 1] - gridDim.x;
}

extern "C" __global__ void add_one(unsigned *x, unsigned n) {
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n)
        x[i] += 1;
}

extern "C" __global__ void uses_local(int *out, int k) {
    volatile int a[64];
    for (int i = 0; i < 64; i++)
        a[i] = i * k;
    out[threadIdx.x] = a[threadIdx.x & 63];
}

/* Busy for `ns` nanoseconds of the GPU's global timer, then write 1. */
extern "C" __global__ void spin(unsigned long long ns, unsigned *done) {
    unsigned long long start;
    unsigned long long now;

    asm volatile("mov.u64 %0, %%globaltimer;" : "=l"(start));
    do {
        asm volatile("mov.u64 %0, %%globaltimer;" : "=l"(now));
    } while (now - start < ns);

    *done = 1;
}

/* Store through a pointer that maps nothing: an MMU fault. */
extern "C" __global__ void fault(unsigned *bad) {
    *bad = 1;
}

/* A trap: a graphics exception, not an MMU fault. */
extern "C" __global__ void trap(void) {
    __trap();
}
