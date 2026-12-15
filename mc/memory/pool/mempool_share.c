/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/pool/mempool_share.c — sharing a stream-ordered pool with another process:
 * the pool's export (a file descriptor the importer takes), a pointer's export
 * (the data that finds it in that pool), and the two imports.  The pool's own
 * state and its allocation are in mempool.c.
 *
 * An export opens a control fd of the pool's own, attaches the GPU to it and
 * exports an empty slot carrying the pool's metadata, one slot per chunk of the
 * range; the caller gets a dup.  A pointer's export puts the chunks it covers
 * into that slot, again for every pointer.  An importer sizes its range from the
 * slot count, and imports and maps a chunk at a pointer's offset the first time
 * one of its pointers is imported (probes/memory/mem_pool_more and
 * mem_pool_edges in libcuda-research).
 */

#include "base/log.h"
#include "base/table.h"
#include "context/context.h"
#include "driver/devnode.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "memory/alloc.h"
#include "memory/pool/mempool.h"
#include "memory/pool/mempool_state.h"

#include <mc/mc.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* libcuda's export metadata and pointer export data, as eight u64 words
 * (probes/memory/mem_pool_more in libcuda-research).  A pool's serial counts
 * the pools the process has made, the device's own included once made, from
 * 1; imports take none.  libcuda's importer refuses a pointer whose pid,
 * serial, uid or size does not match. */
enum {
    META_KIND = 0, /* 5 in every run; not decoded */
    META_PID = 1,
    META_SERIAL = 2,
    META_UID = 3,
    META_LOCATION = 4, /* the device ordinal << 32 | CU_MEM_LOCATION_TYPE_DEVICE */
    META_CHUNK_SHIFT = 5,
};

/* The eight words of a pointer's export (the public struct's reserved[]), as
 * libcuda's CUmemPoolPtrExportData carries them (probes/memory/mem_pool_more in
 * libcuda-research): the pool's identity, the piece's offset from the range's
 * base, its size as the caller asked for it, and the block id. */
enum {
    SHARE_PID = 0,
    SHARE_SERIAL = 1,
    SHARE_UID = 2,
    SHARE_OFFSET = 3, /* from the range's base */
    SHARE_SIZE = 4,   /* as requested, not rounded to units */
    /* libcuda's memory block id of the pointer's last chunk, plus one; its
     * importer does not read it.  A chunk takes two ids (new_chunk_id). */
    SHARE_BLOCK = 5,
};

/* measured: A2 615.71.09; varies with libcuda's export format; not decoded. */
#define META_KIND_VALUE 5
#define META_LOCATION_DEVICE 1ULL /* CU_MEM_LOCATION_TYPE_DEVICE, under the ordinal */

static_assert(sizeof(mc_mem_pool_ptr_export_t) == 8 * sizeof(uint64_t),
              "the export data is libcuda's eight words");

/* The pool's control fd with its metadata, made on its first export: an fd
 * of its own, attached to the GPU, with an empty slot exported to it, as
 * libcuda makes it.  RM's id for the GPU is asked once per context. */
static mc_status_t export_fd(mc_mem_pool_t *pool) {
    mc_ctx_t *ctx = pool->ctx;
    uint64_t meta[8] = {[META_KIND] = META_KIND_VALUE,
                        [META_PID] = pool->pid,
                        [META_SERIAL] = pool->serial,
                        [META_UID] = pool->uid,
                        [META_LOCATION] = (uint64_t)ctx->device_index << 32 | META_LOCATION_DEVICE,
                        [META_CHUNK_SHIFT] = MC_POOL_CHUNK_SHIFT};
    NvHandle none = 0;
    int fd;

    if (pool->export_fd >= 0) {
        return MC_OK;
    }

    if (ctx->gpu_id == 0 &&
        mc__rm_gpu_id(ctx->ctl_fd, ctx->h_client, ctx->h_subdevice, &ctx->gpu_id) != NV_OK) {
        return MC_EIOCTL;
    }

    fd = open(MC_CONTROL_DEV_PATH, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return MC_EIOCTL;
    }

    if (mc__rm_attach_gpu_to_fd(fd, ctx->gpu_id) != NV_OK ||
        mc__rm_export_objects(ctx->ctl_fd, ctx->h_client, fd, ctx->h_device,
                              (NvU16)pool->max_chunks, (const NvU8 *)meta, &none, 1, 0) != NV_OK) {
        close(fd);
        return MC_EIOCTL;
    }

    pool->export_fd = fd;
    return MC_OK;
}

mc_status_t mc_mem_pool_export(mc_mem_pool_t *pool, unsigned flags, int *fd) {
    MC_PROCESS_GUARD();
    mc_status_t st;

    if (pool == nullptr || fd == nullptr || !pool->shareable || pool->imported || pool->destroyed) {
        return MC_EINVAL;
    }

    /* The flags argument is reserved and must be 0 (memory/mem_claims_pool, flags-nonzero). */
    if (flags != 0) {
        return MC_EINVAL;
    }

    st = export_fd(pool);
    if (st != MC_OK) {
        return st;
    }

    *fd = dup(pool->export_fd);
    return *fd >= 0 ? MC_OK : MC_EIOCTL;
}

mc_status_t mc_mem_pool_export_pointer(mc_ctx_t *ctx, void *p, mc_mem_pool_ptr_export_t *out) {
    MC_CTX_GUARD(ctx);
    mc_alloc_t *slot;
    mc_mem_pool_t *pool;
    uint32_t first;
    uint32_t last;
    NvU64 offset;
    uint64_t share[8] = {};
    mc_status_t st;

    if (ctx == nullptr || p == nullptr || out == nullptr) {
        return MC_EINVAL;
    }

    slot = mc__alloc_table_lookup(ctx, p);
    if (slot == nullptr || slot->kind != MC_ALLOC_MEMPOOL || !slot->mempool->shareable ||
        slot->mempool->imported) {
        return MC_EINVAL;
    }

    pool = slot->mempool;
    st = export_fd(pool);
    if (st != MC_OK) {
        return st;
    }

    /* Every chunk the piece covers, again for each pointer, as libcuda. */
    offset = slot->gpu_va - pool->base;
    first = (uint32_t)(offset / MC_POOL_CHUNK_BYTES);
    last = (uint32_t)((offset + slot->requested - 1) / MC_POOL_CHUNK_BYTES);
    if (mc__rm_export_objects(ctx->ctl_fd, ctx->h_client, pool->export_fd, ctx->h_device, 0,
                              nullptr, &pool->h_chunk[first], (NvU16)(last - first + 1),
                              (NvU16)first) != NV_OK) {
        return MC_EIOCTL;
    }

    share[SHARE_PID] = pool->pid;
    share[SHARE_SERIAL] = pool->serial;
    share[SHARE_UID] = pool->uid;
    share[SHARE_OFFSET] = offset;
    share[SHARE_SIZE] = slot->requested;
    share[SHARE_BLOCK] = pool->chunk_id[last] + 1;
    memcpy(out->reserved, share, sizeof(share));
    return MC_OK;
}

mc_status_t mc_mem_pool_import(mc_ctx_t *ctx, int fd, unsigned flags, mc_mem_pool_t **out_pool) {
    MC_CTX_GUARD(ctx);
    uint64_t meta[8];
    NvU16 slots = 0;
    mc_mem_pool_t *pool;

    if (out_pool == nullptr) {
        return MC_EINVAL;
    }

    *out_pool = nullptr;

    if (ctx == nullptr || fd < 0 || flags != 0) {
        return MC_EINVAL;
    }

    if (mc__rm_export_object_info(ctx->ctl_fd, ctx->h_client, fd, &slots, (NvU8 *)meta) != NV_OK) {
        return MC_EIOCTL;
    }

    if (meta[META_KIND] != META_KIND_VALUE || meta[META_CHUNK_SHIFT] != MC_POOL_CHUNK_SHIFT ||
        slots == 0) {
        MC_ERROR_LOG("mc_mem_pool_import: fd %d is not a pool's export", fd);
        return MC_EINVAL;
    }

    /* A pool imported already is the same pool, as libcuda gives it back. */
    for (pool = ctx->mempools; pool != nullptr; pool = pool->next) {
        if (pool->imported && !pool->destroyed && pool->pid == meta[META_PID] &&
            pool->serial == meta[META_SERIAL] && pool->uid == meta[META_UID]) {
            *out_pool = pool;
            return MC_OK;
        }
    }

    pool = mc__mempool_new(ctx, (NvU64)slots * MC_POOL_CHUNK_BYTES, 0);
    if (pool == nullptr) {
        return MC_EALLOC;
    }

    pool->imported = true;
    pool->pid = meta[META_PID];
    pool->serial = meta[META_SERIAL];
    pool->uid = meta[META_UID];
    pool->export_fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    pool->next = ctx->mempools;
    ctx->mempools = pool;
    if (pool->export_fd < 0) {
        pool->destroyed = true;
        mc__mempool_finish(pool, false);
        return MC_EALLOC;
    }

    *out_pool = pool;
    return MC_OK;
}

/* Import the `count` chunks from `first` in one call, as libcuda imports a
 * pointer's chunks (probes/memory/mem_pool_more), then map each. */
static bool span_known(const mc_mem_pool_t *pool, uint32_t first, uint32_t count) {
    for (size_t i = 0; i < pool->n_spans; i++) {
        if (pool->spans[i].first == first && pool->spans[i].count == count) {
            return true;
        }
    }

    return false;
}

static bool note_span(mc_mem_pool_t *pool, uint32_t first, uint32_t count) {
    if (count == 1 || span_known(pool, first, count)) {
        return true;
    }

    if (pool->n_spans == (size_t)pool->cap_spans) {
        mc_pool_span_t *grown =
            mc__table_grow(pool->spans, &pool->cap_spans, sizeof(*pool->spans), 4);
        if (grown == nullptr) {
            return false;
        }

        pool->spans = grown;
    }

    pool->spans[pool->n_spans++] = (mc_pool_span_t){first, count};
    return true;
}

/* The chunks a pointer spans, as libcuda imports them
 * (probes/memory/mem_pool_edges): nothing if its one chunk, or the span of
 * several, was imported before; else every chunk of the span in one call,
 * then chunk by chunk, a new one mapped, one held already checked against
 * the new handle, which is freed.  What libcuda does with an answer of "not
 * duplicates" is not measured: the question is asked and not acted on.  After
 * a failed map the remaining new handles are only freed.
 *
 * A range past the exporter's last chunk is refused by its map, which libcuda
 * reports as an invalid value (memory/mem_pool_edges, size/16MiB); RM
 * refusing the import itself is not measured. */
/* One RM import takes at most 128 objects (NV0000_CTRL_OS_UNIX_IMPORT_OBJECTS_TO_FD_MAX_OBJECTS,
 * ctrl0000unix.h).  A span longer than that is passed on unsplit, and not checked. */
static mc_status_t import_chunks(mc_mem_pool_t *pool, uint32_t first, uint32_t last) {
    mc_ctx_t *ctx = pool->ctx;
    uint32_t count = last - first + 1;
    NvHandle *got;
    bool held = true;
    bool ok = true;

    for (uint32_t c = first; c <= last; c++) {
        held = held && pool->h_chunk[c] != 0;
    }

    if (held && (count == 1 || span_known(pool, first, count))) {
        return MC_OK;
    }

    got = calloc(count, sizeof(*got));
    if (got == nullptr) {
        return MC_EALLOC;
    }

    if (mc__rm_import_objects(ctx->ctl_fd, ctx->h_client, pool->export_fd, ctx->h_device,
                              (NvU16)first, (NvU16)count, got) != NV_OK) {
        free(got);
        return MC_EIOCTL;
    }

    for (uint32_t c = first; c <= last; c++) {
        NvHandle h = got[c - first];

        if (pool->h_chunk[c] != 0 || !ok) {
            if (pool->h_chunk[c] != 0 && ok) {
                mc__rm_objects_are_duplicates(ctx->ctl_fd, ctx->h_client, pool->h_chunk[c], h);
            }

            mc__rm_free_handle(ctx->ctl_fd, ctx->h_client, ctx->h_client, h, "pool_chunk_dup");
            continue;
        }

        pool->h_chunk[c] = h;
        pool->chunk_id[c] = mc__mempool_new_chunk_id();
        ok = mc__uvm_map_external_allocation_at(ctx->uvm_fd, ctx->dev_fd, ctx->h_client,
                                                ctx->gpu_inst_uuid, h,
                                                pool->base + (NvU64)c * MC_POOL_CHUNK_BYTES,
                                                MC_POOL_CHUNK_BYTES, 0, "pool") == NV_OK;
        if (!ok) {
            mc__mempool_free_chunk(pool, c);
        }
    }

    free(got);
    if (!ok) {
        return MC_EINVAL;
    }

    return note_span(pool, first, count) ? MC_OK : MC_EALLOC;
}

mc_status_t mc_mem_pool_import_pointer(mc_mem_pool_t *pool, const mc_mem_pool_ptr_export_t *data,
                                       void **out_ptr) {
    MC_PROCESS_GUARD();
    uint64_t share[8];
    mc_alloc_t *slot;
    NvU64 offset;
    NvU64 size;
    uint32_t last;
    mc_status_t rc;

    if (out_ptr == nullptr) {
        return MC_EINVAL;
    }

    *out_ptr = nullptr;

    if (pool == nullptr || data == nullptr || !pool->imported || pool->destroyed) {
        return MC_EINVAL;
    }

    memcpy(share, data->reserved, sizeof(share));
    offset = share[SHARE_OFFSET];
    size = share[SHARE_SIZE];
    if (share[SHARE_PID] != pool->pid || share[SHARE_SERIAL] != pool->serial ||
        share[SHARE_UID] != pool->uid || offset % MC_POOL_UNIT_BYTES != 0 ||
        offset + size > pool->size) {
        return MC_EINVAL;
    }

    /* A size of 0, as libcuda (mem_pool_import_size): refused while the same
     * pointer's import stands, not supported unless another import holds its
     * chunk, else taken with no call, as a pointer whose free fails. */
    if (size == 0) {
        const mc_alloc_t *same =
            mc__alloc_table_lookup(pool->ctx, (void *)(uintptr_t)(pool->base + offset));

        if (same != nullptr && same->mempool == pool) {
            return MC_EILLEGAL_STATE;
        }

        if (offset / MC_POOL_CHUNK_BYTES >= pool->max_chunks ||
            pool->h_chunk[offset / MC_POOL_CHUNK_BYTES] == 0) {
            return MC_EUNSUPPORTED;
        }
    }

    last = (uint32_t)((offset + (size != 0 ? size : 1) - 1) / MC_POOL_CHUNK_BYTES);
    slot = mc__alloc_table_insert(pool->ctx);
    if (slot == nullptr || !mc__mempool_cover(pool, last + 1)) {
        return MC_EALLOC;
    }

    if (last + 1 > pool->chunks) {
        pool->chunks = last + 1;
    }

    rc = import_chunks(pool, (uint32_t)(offset / MC_POOL_CHUNK_BYTES), last);
    if (rc != MC_OK) {
        mc__mempool_release_to(pool, pool->threshold);
        return rc;
    }

    mc__mempool_note_reserved(pool);
    *out_ptr =
        mc__mempool_record(pool, slot, (uint32_t)(offset / MC_POOL_UNIT_BYTES),
                           (uint32_t)((size + MC_POOL_UNIT_BYTES - 1) / MC_POOL_UNIT_BYTES), size);
    return MC_OK;
}
