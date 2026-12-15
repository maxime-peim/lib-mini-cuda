/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Pointer attributes, as cuPointerGetAttribute reads them, answered from the
 * allocation table with no driver call.
 */
#ifndef MC_POINTER_H
#define MC_POINTER_H

#include <mc/mc_types.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pointer attributes, as cuPointerGetAttribute.  Each value is CUDA's
 * CU_POINTER_ATTRIBUTE_* number, so code from the driver API keeps its
 * constants.  The comment is the type written to `out`; the values are
 * libcuda's, measured on an A2 (libcuda-research, memory/mem_pointer). */
typedef enum {
    MC_POINTER_ATTR_CONTEXT = 1,                 /* mc_ctx_t *: NULL for pool memory */
    MC_POINTER_ATTR_MEMORY_TYPE = 2,             /* uint32_t: mc_memory_type_t */
    MC_POINTER_ATTR_DEVICE_POINTER = 3,          /* uint64_t: the GPU VA */
    MC_POINTER_ATTR_HOST_POINTER = 4,            /* void *: the CPU VA, host memory only */
    MC_POINTER_ATTR_P2P_TOKENS = 5,              /* mc_pointer_p2p_tokens_t */
    MC_POINTER_ATTR_SYNC_MEMOPS = 6,             /* uint32_t: see mc_pointer_set_attribute */
    MC_POINTER_ATTR_BUFFER_ID = 7,               /* uint64_t: the allocation's, process-wide */
    MC_POINTER_ATTR_IS_MANAGED = 8,              /* uint32_t: 1 for mc_malloc_managed */
    MC_POINTER_ATTR_DEVICE_ORDINAL = 9,          /* int32_t: the context's device index */
    MC_POINTER_ATTR_IS_LEGACY_IPC_CAPABLE = 10,  /* uint32_t: 1 for mc_malloc_device */
    MC_POINTER_ATTR_RANGE_START = 11,            /* uint64_t: as mc_mem_get_address_range */
    MC_POINTER_ATTR_RANGE_SIZE = 12,             /* uint64_t: the size asked for */
    MC_POINTER_ATTR_MAPPED = 13,                 /* uint32_t: 1 */
    MC_POINTER_ATTR_ALLOWED_HANDLE_TYPES = 14,   /* uint64_t: the pool's mc_mem_handle_type_t */
    MC_POINTER_ATTR_GPUDIRECT_RDMA_CAPABLE = 15, /* uint32_t: 1 if registered for RDMA */
    MC_POINTER_ATTR_ACCESS_FLAGS = 16,           /* uint32_t: MC_POINTER_ACCESS_READWRITE */
    MC_POINTER_ATTR_MEMPOOL_HANDLE = 17,         /* mc_mem_pool_t *: NULL outside a pool */
    MC_POINTER_ATTR_MAPPING_SIZE = 18,           /* uint64_t: the driver object holding it */
    MC_POINTER_ATTR_MAPPING_BASE = 19,           /* uint64_t: that object's base */
    MC_POINTER_ATTR_MEMORY_BLOCK_ID = 20,        /* uint64_t: its block's or chunk's */
    MC_POINTER_ATTR_HW_DECOMPRESS_CAPABLE = 21,  /* uint32_t: 1 for mc_malloc_device */
} mc_pointer_attr_t;

/* MC_POINTER_ATTR_MEMORY_TYPE, numbered as CUmemorytype. */
typedef enum {
    MC_MEMORY_TYPE_HOST = 1,
    MC_MEMORY_TYPE_DEVICE = 2,
} mc_memory_type_t;

/* Access flags, numbered as CUmemAccess_flags.  MC_POINTER_ATTR_ACCESS_FLAGS
 * is READWRITE: the CPU and GPU may both read and write. */
#define MC_POINTER_ACCESS_NONE 0u
#define MC_POINTER_ACCESS_READ 1u
#define MC_POINTER_ACCESS_READWRITE 3u

/* MC_POINTER_ATTR_P2P_TOKENS, laid out as CUDA_POINTER_ATTRIBUTE_P2P_TOKENS.
 * va_space_token is what the driver gave the GPU VA space when libmc
 * registered it for GPUDirect RDMA; p2p_token is 0, as libcuda reports it. */
typedef struct {
    uint64_t p2p_token;
    uint32_t va_space_token;
} mc_pointer_p2p_tokens_t;

/* One attribute of the allocation containing `ptr`, from libmc's own tables:
 * no driver call.  `ptr` may be another context's, and `ctx` may be nullptr
 * for no context, as libcuda answers from any context or none: the values are
 * the owner's, MC_POINTER_ATTR_CONTEXT naming it.  With no context
 * MC_POINTER_ATTR_DEVICE_POINTER is MC_ECONTEXT, as libcuda refuses it.  A
 * carrier allocation (mc_experimental.h) is not known here.
 * A query racing the free of the same pointer is the caller's race, as with
 * libcuda: it may read the freed allocation's pool.  MC_EINVAL leaves `out` alone when no
 * allocation contains `ptr`; for one that has no such value (the host pointer of device memory, the
 * P2P tokens of host memory or of an unregistered block) it writes zeros and returns MC_EINVAL, as
 * libcuda does. */
MC_API mc_status_t mc_pointer_get_attribute(mc_ctx_t *ctx, const void *ptr, mc_pointer_attr_t attr,
                                            void *out);

/* Set an attribute of the allocation containing `ptr`, as
 * cuPointerSetAttribute: only MC_POINTER_ATTR_SYNC_MEMOPS, a uint32_t that
 * reads back as 1 if nonzero, else 0.  Until set it reads 0, and a single
 * query of P2P tokens that succeeds sets it to 1, as libcuda's does.  libmc
 * stores it; what it changes in a copy is not measured.  MC_EINVAL for
 * another attribute or an unknown pointer. */
MC_API mc_status_t mc_pointer_set_attribute(mc_ctx_t *ctx, const void *ptr, mc_pointer_attr_t attr,
                                            const void *value);

/* Several attributes at once, as cuPointerGetAttributes, written in order
 * into data[i].  Unlike the single query, an unknown `ptr` is not an error:
 * every attribute gets the default libcuda writes (memory type 0, device and
 * host pointer `ptr`, ordinal -1, access flags read-write, 0 otherwise; the
 * range is left alone), and a missing host pointer reads as 0.  P2P tokens
 * are refused in a batch, as libcuda refuses them: MC_EINVAL, with the
 * attributes before it already written.  `ctx` and `ptr` as for
 * mc_pointer_get_attribute, except that with no context the batch answers
 * MC_POINTER_ATTR_DEVICE_POINTER too, as libcuda's does. */
MC_API mc_status_t mc_pointer_get_attributes(mc_ctx_t *ctx, const void *ptr, unsigned count,
                                             const mc_pointer_attr_t *attrs, void **data);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_POINTER_H */
