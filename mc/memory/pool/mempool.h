/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/pool/mempool.h — the core of the stream-ordered pool, as mc_free, the
 * context and stream/pool.c need it, implemented by memory/pool/mempool.c.  Nothing
 * here names a stream or a channel: the reuse decisions are stream/pool.c's.  The
 * data model is at the top of memory/pool/mempool.c.
 */
#ifndef MC_MEMORY_POOL_MEMPOOL_H
#define MC_MEMORY_POOL_MEMPOOL_H

#include "context/context.h"
#include "memory/pool/mempool_state.h"

#include <mc/mc.h>

/* mc_free of a pool pointer, with the context idle: the piece is free to
 * every stream at once, and free chunks above the threshold are released. */
void mc__mempool_free_now(mc_ctx_t *ctx, mc_alloc_t *slot);

/* Release the pool: its chunks, its UVM range and its address space.  Called
 * by mc_fini once no channel can touch them; the marker block goes after it
 * (mc__mempool_marks_fini, stream/mempool_marks.h). */
void mc__mempool_fini(mc_ctx_t *ctx);

/* MC_POINTER_ATTR_MEMORY_BLOCK_ID of the byte `off` into a pool piece: the id
 * of the chunk that byte is in, as libcuda (probes/memory/mem_pool_more: a
 * piece over two chunks reads each chunk's id). */
uint64_t mc__mempool_block_id(const mc_alloc_t *slot, uint64_t off);

/* MC_POINTER_ATTR_ALLOWED_HANDLE_TYPES of a pool's pieces. */
mc_mem_handle_type_t mc__mempool_handle_types(const mc_mem_pool_t *pool);

/* Helpers the pool's files share (mempool.c, mempool_share.c).  A new pool over
 * a range of `size` bytes that may map `limit` chunks (0: all), or nullptr. */
mc_mem_pool_t *mc__mempool_new(mc_ctx_t *ctx, NvU64 size, uint32_t limit);

/* Room in the bitmap for `chunks` chunks, the new ones free.  False when it
 * cannot grow. */
bool mc__mempool_cover(mc_mem_pool_t *pool, uint32_t chunks);

/* Raise the reserved high-water mark to what the pool holds now. */
void mc__mempool_note_reserved(mc_mem_pool_t *pool);

/* Record a piece of `pool` at `unit`, `count` units long, `n` bytes asked:
 * fill `slot` as a pool piece and return its pointer. */
void *mc__mempool_record(mc_mem_pool_t *pool, mc_alloc_t *slot, uint32_t unit, uint32_t count,
                         NvU64 n);

/* Release free chunks from the end while the pool keeps at least `keep` bytes. */
void mc__mempool_release_to(mc_mem_pool_t *pool, NvU64 keep);

/* Release the RM handle of chunk `c` of `pool`. */
void mc__mempool_free_chunk(mc_mem_pool_t *pool, uint32_t c);

/* Free the pool: its UVM range, its chunks when `teardown` is set, its address
 * range and the pool itself.  Without `teardown` the chunks are already gone. */
void mc__mempool_finish(mc_mem_pool_t *pool, bool teardown);

/* A new memory-block id for a chunk.  libcuda's export names the id after it,
 * so that one is taken too (mempool_share.c, SHARE_BLOCK). */
uint64_t mc__mempool_new_chunk_id(void);

/* The pool's units: the bitmap's length in 512-byte units, its chunks' units. */
uint32_t mc__mempool_units(const mc_mem_pool_t *pool);

/* A pool piece's units and bytes are given back for its free: `*out_unit` and
 * `*out_count` are the run it held, cleared from `used`. */
void mc__mempool_unuse(mc_mem_pool_t *pool, const mc_alloc_t *slot, uint32_t *out_unit,
                       uint32_t *out_count);

/* The common end of a synchronize, a destroy and a free: release free chunks
 * down to `keep` bytes, and finish a destroyed pool that holds no chunk. */
void mc__mempool_settle(mc_mem_pool_t *pool, NvU64 keep);

/* Map `add` more chunks at the pool's end: every RM allocation, then every
 * mapping, as libcuda grows.  Past the pool's limit, the chunks made so far
 * are freed, as libcuda frees them.  False when the pool cannot grow. */
bool mc__mempool_grow(mc_mem_pool_t *pool, uint32_t add);

/* Append a pending free to `pool`.  False when the list cannot grow. */
bool mc__mempool_add_pending(mc_mem_pool_t *pool, mc_pool_pending_t e);

/* Remove pending entry `i`: the last entry moves into its place. */
void mc__mempool_drop_pending(mc_mem_pool_t *pool, size_t i);

#endif /* MC_MEMORY_POOL_MEMPOOL_H */
