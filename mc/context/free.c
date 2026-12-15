/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * context/free.c — mc_free and mc_host_unregister: a context-scoped wait, then
 * memory/'s release.
 *
 * libcuda's cuMemFree waits for all of the context's queued work, not only
 * the work that uses the memory, and for no other context's, except for a
 * stream-ordered pointer, which it frees at once
 * (cards/memory/cuMemFree.md in libcuda-research).  That wait is the
 * context's, so it is made here; memory/alloc.c owns the table and the
 * release (mc__alloc_release), which mc_fini shares.
 *
 * With no context, both act in the pointer's owner, as libcuda's do
 * (memory/mem_states, no_ctx).  mc_free(NULL) is a no-op and
 * mc_host_unregister(NULL) MC_EINVAL, as libcuda's.
 */

#include "base/log.h"
#include "context/context.h"
#include "memory/alloc.h"
#include "memory/ptr_index.h"
#include "stream/stream.h"

#include <mc/mc.h>

mc_status_t mc_host_unregister(mc_ctx_t *ctx, void *ptr) {
    MC_CTX_GUARD(ctx);
    mc_alloc_t *slot;
    mc_status_t rc;

    /* As libcuda's (memory/mem_claims_host, cuMemHostUnregister/null). */
    if (ptr == nullptr) {
        return MC_EINVAL;
    }

    if (ctx == nullptr) {
        ctx = mc__ptr_index_owner(ptr);
        if (ctx == nullptr) {
            return MC_EINVAL;
        }
    }

    slot = mc__alloc_table_lookup(ctx, ptr);
    if (slot == nullptr) {
        NvU64 off = 0;

        MC_WARN_LOG("mc_host_unregister(%p): not found in allocation table", ptr);
        /* Inside an allocation is an argument error, a pointer no allocation holds is
         * not registered (memory/mem_claims_host: interior, never-registered). */
        if (mc__alloc_table_find(ctx, ptr, &off) != nullptr) {
            return MC_EINVAL;
        }

        return MC_EHOST_MEMORY_NOT_REGISTERED;
    }

    if (slot->kind != MC_ALLOC_HOST_REGISTERED) {
        MC_WARN_LOG("mc_host_unregister(%p): pointer was not registered by mc_host_register", ptr);
        return MC_EINVAL;
    }

    rc = mc__ctx_wait_idle(ctx);
    if (rc != MC_OK) {
        MC_ERROR_LOG("mc_host_unregister(%p): queued work did not finish; keeping the mapping",
                     ptr);
        return rc;
    }

    mc__alloc_release(ctx, slot, true);
    return MC_OK;
}

/* The release itself is mc__alloc_release, shared with mc_fini. */
mc_status_t mc_free(mc_ctx_t *ctx, void *p) {
    MC_CTX_GUARD(ctx);
    mc_alloc_t *slot;
    mc_status_t rc;

    if (p == nullptr) {
        return MC_OK;
    }

    if (ctx == nullptr) {
        ctx = mc__ptr_index_owner(p);
        if (ctx == nullptr) {
            return MC_EINVAL;
        }
    }

    slot = mc__alloc_table_lookup(ctx, p);
    if (slot == nullptr) {
        return MC_EINVAL;
    }

    /* libcuda refuses cuMemFree of a device pointer from a host function, even one allocated
     * before the launch (libcuda-research stream/host_func_call, free_pre).  A pool piece's
     * free (cuMemFreeAsync) is not measured from a function, so it is not refused here. */
    if (slot->kind != MC_ALLOC_MEMPOOL && mc__ctx_on_worker(ctx)) {
        return MC_ENOT_PERMITTED;
    }

    /* Queued copies may still name this buffer, and unmapping it under a
     * running copy faults the channel: keep it rather than do that.  A pool
     * piece is freed at once, as libcuda's cuMemFree of a stream-ordered
     * pointer does not wait (memory/mem_claims_alloc, pool-no-implicit-sync). */
    rc = slot->kind == MC_ALLOC_MEMPOOL ? MC_OK : mc__ctx_wait_idle(ctx);
    if (rc != MC_OK) {
        MC_ERROR_LOG("mc_free(%p): queued work did not finish; keeping the allocation", p);
        return rc;
    }

    mc__alloc_release(ctx, slot, true);
    return MC_OK;
}
