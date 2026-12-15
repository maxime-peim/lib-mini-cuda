/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * copy.cu — libmc's device-to-device copy kernels.  libcuda runs a
 * device-to-device or managed copy as a compute launch on the stream's
 * graphics channel, not on a copy engine (libcuda-research stream/pool_map).
 * These kernels are libmc's own: grid-stride, each one copying the widest
 * element that both pointers' alignment allows.
 *
 * The kernels target (cmake/LibmcKernels.cmake) compiles this file per
 * architecture into mc/arch/<arch>/copy_cubin.h with tools/gen_kernel_cubin.sh,
 * and checks that mc_copy_16 moves 16 bytes per access.
 */

#define MC_COPY_KERNEL(name, T)                                                                    \
    extern "C" __global__ void name(T *__restrict__ dst, const T *__restrict__ src,                \
                                    unsigned long long n) {                                        \
        unsigned long long stride = (unsigned long long)gridDim.x * blockDim.x;                    \
                                                                                                   \
        for (unsigned long long i = (unsigned long long)blockIdx.x * blockDim.x + threadIdx.x;     \
             i < n; i += stride) {                                                                 \
            dst[i] = src[i];                                                                       \
        }                                                                                          \
    }

MC_COPY_KERNEL(mc_copy_16, uint4)        /* both pointers 16-byte aligned */
MC_COPY_KERNEL(mc_copy_4, unsigned int)  /* both pointers 4-byte aligned  */
MC_COPY_KERNEL(mc_copy_1, unsigned char) /* anything else                 */
