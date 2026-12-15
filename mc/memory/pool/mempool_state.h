/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/pool/mempool_state.h — what one stream-ordered pool records, and the
 * constants its files share: memory/pool/mempool.c (the pool core), stream/pool.c
 * (placement and reuse), stream/mempool_marks.c (free markers) and
 * memory/pool/mempool_share.c (export and import).  The data model is at the top of
 * memory/pool/mempool.c.
 */
#ifndef MC_MEMORY_POOL_MEMPOOL_STATE_H
#define MC_MEMORY_POOL_MEMPOOL_STATE_H

#include "context/context.h"
#include "gpu/device_table.h"
#include "gpu/gpu.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <stddef.h>
#include <stdint.h>

/* measured: A2 615.71.09; varies with libcuda's pool policy.
 * A chunk is 32 MiB of vidmem: the unit a pool's range grows and is trimmed by
 * (cards/memory/cuMemAllocAsync.md in libcuda-research).  Its shift is the one
 * an export records, and an importer refuses another. */
#define MC_POOL_CHUNK_BYTES (32ULL << 20)
#define MC_POOL_CHUNK_SHIFT 25

/* A reservation is its ranges' address space, rounded up to this many bytes
 * (cards/memory/cuMemAllocAsync.md). */
#define MC_POOL_RESERVE_ROUND (512ULL << 20)

/* Allocations are placed in units of this many bytes, first fit; measured at
 * +0x200 steps (cards/memory/cuMemAllocAsync.md). */
#define MC_POOL_UNIT_BYTES 512ULL
#define MC_POOL_CHUNK_UNITS ((uint32_t)(MC_POOL_CHUNK_BYTES / MC_POOL_UNIT_BYTES))
#define MC_POOL_CHUNK_WORDS (MC_POOL_CHUNK_UNITS / 64)

/* channel/ ranks above memory/: a pending piece only names the channel. */
typedef struct mc_channel mc_channel_t;

/* A piece freed by mc_free_async that the other streams may not reuse yet.
 * `unit` and `count` are its units, `stream` the stream that freed it (compared
 * only; null once that stream is destroyed), and `ch` and `payload` the
 * submission of its channel that retires it. */
typedef struct {
    uint32_t unit;
    uint32_t count;
    const mc_stream_t *stream;
    const mc_channel_t *ch;
    uint32_t payload;
} mc_pool_pending_t;

/* A non-pool pointer that mc_free_async was given on `stream` (compared only;
 * null once that stream is destroyed): freed at a synchronize of that stream,
 * or for a destroyed one at any synchronize after `ch` reaches `payload`. */
typedef struct {
    void *p;
    const mc_stream_t *stream;
    const mc_channel_t *ch;
    uint32_t payload;
} mc_pool_later_t;

/* A run of imported chunks, from `first`, `count` long: an importer's
 * pointers that span more than one chunk. */
typedef struct {
    uint32_t first;
    uint32_t count;
} mc_pool_span_t;

/* A reservation: the address space that pools' ranges are packed into, listed
 * from ctx->mempool_reservations.  It is unmapped with its last range. */
struct mc_mempool_reservation {
    NvU64 base;
    NvU64 size;
    NvU64 end; /* after its last range */
    int ranges;
    struct mc_mempool_reservation *next;
};

/* A stream-ordered pool: one UVM external range and the chunks that back it,
 * and the state of the pieces carved from it. */
struct mc_mem_pool {
    mc_ctx_t *ctx;
    mc_mem_pool_t *next;                /* the context's created and imported pools */
    struct mc_mempool_reservation *res; /* the reservation holding the range */
    NvU64 base;                         /* the range's GPU VA, equal to its CPU VA */
    NvU64 size;                         /* the range's size */
    uint32_t max_chunks;                /* size / MC_POOL_CHUNK_BYTES */
    uint32_t chunk_limit;               /* chunks the pool may map: max_size's, else max_chunks */
    uint32_t chunks;                    /* chunks from base, mapped or (imported) not */
    NvHandle *h_chunk;                  /* RM handle of each chunk; 0 where none is held */
    uint64_t *chunk_id;                 /* MC_POINTER_ATTR_MEMORY_BLOCK_ID of each chunk */
    mc_pool_span_t *spans;              /* an importer's imports of more than one chunk */
    size_t n_spans;
    int cap_spans;
    uint64_t *used;             /* one bit per unit of the chunks: set while a piece holds it */
    mc_pool_pending_t *pending; /* frees not yet reusable by every stream */
    size_t n_pending;
    int cap_pending;
    mc_pool_later_t *later; /* non-pool frees waiting for their channel */
    size_t n_later;
    int cap_later;
    NvU64 used_bytes;
    NvU64 used_high;
    NvU64 reserved_high;
    NvU64 threshold; /* MC_MEM_POOL_ATTR_RELEASE_THRESHOLD: bytes kept after a synchronize */
    NvU64 max_size;  /* MC_MEM_POOL_ATTR_MAX_POOL_SIZE of a created pool: max_size in chunks */
    bool reuse_events;
    bool reuse_opportunistic;
    bool reuse_internal;
    bool shareable;                       /* created with a POSIX fd handle type: exportable */
    const mc_gpu_t *peer[MC_MAX_DEVICES]; /* by CUDA ordinal: granted READWRITE */
    bool imported;
    bool destroyed;
    int export_fd;   /* the exporter's control fd, or the importer's dup; -1 */
    uint64_t pid;    /* the exporting process */
    uint64_t serial; /* the exporter's count of the pools it made, this one's */
    uint64_t uid;    /* the exporter's identity for this pool, checked on import */
};

#endif /* MC_MEMORY_POOL_MEMPOOL_STATE_H */
