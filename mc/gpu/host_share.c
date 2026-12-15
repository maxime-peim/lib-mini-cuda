/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/host_share.c — pinned host memory is the process's, as libcuda's: each
 * UVM range is duplicated into every GPU with a context and mapped for it.
 * Declared in gpu/host_share.h; the process state is gpu/state.h's.
 */

#include "gpu/host_share.h"

#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/state.h"

#include <nvtypes.h>

#include <nvstatus.h>

#include <pthread.h>
#include <stdlib.h>

/* One UVM range of pinned host memory.  libcuda's host memory is the
 * process's: each range is duplicated into every GPU with a context and mapped
 * for it, a GPU's first context maps the ranges already there and its last
 * unmaps them (cards/memory/cuMemAllocHost.md, probe memory/mem_host_peer in
 * libcuda-research). */
typedef struct host_range {
    struct host_range *next;
    NvU64 base;
    NvU64 length;
    NvU64 offset;
    NvHandle h_mem;
    int owner;                    /* probe index */
    NvHandle dup[MC_MAX_DEVICES]; /* per probe index; 0 where not mapped */
} host_range_t;

/* shortcut: a list searched by base under mc__drv.lock; fine for the handful of
 * host ranges a process pins, index it if that grows. */
static host_range_t *g_host_ranges;

/* Map `r` for GPU `gi` as libcuda does: the memory duplicated into the GPU's
 * device, then mapped for it under the original handle. */
static NV_STATUS range_share(host_range_t *r, int gi) {
    mc_gpu_slot_t *g = &mc__drv.gpus[gi];
    NvHandle h = mc__gpu_take_handle();
    NV_STATUS st = mc__rm_dup_object(mc__drv.ctl_fd, mc__drv.client, g->h_device, h, r->h_mem);

    if (st != NV_OK) {
        return st;
    }

    st = mc__uvm_map_external_allocation_at(mc__drv.uvm_fd, mc__drv.ctl_fd, mc__drv.client,
                                            g->inst_uuid, r->h_mem, r->base, r->length, r->offset,
                                            "host_peer");
    if (st != NV_OK) {
        mc__rm_free_handle(mc__drv.ctl_fd, mc__drv.client, g->h_device, h, "host_peer_dup");
        return st;
    }

    r->dup[gi] = h;
    return NV_OK;
}

/* Undo range_share for GPU `gi`: unmap, then free the duplicate. */
static void range_unshare(host_range_t *r, int gi) {
    mc_gpu_slot_t *g = &mc__drv.gpus[gi];

    if (r->dup[gi] == 0) {
        return;
    }

    mc__uvm_unmap_buffer(mc__drv.uvm_fd, g->inst_uuid, r->base, r->length, "host_peer");
    mc__rm_free_handle(mc__drv.ctl_fd, mc__drv.client, g->h_device, r->dup[gi], "host_peer_dup");
    r->dup[gi] = 0;
}

static void range_unshare_all(host_range_t *r) {
    for (int gi = 0; gi < MC_MAX_DEVICES; gi++) {
        range_unshare(r, gi);
    }
}

NV_STATUS mc__host_share(const mc_gpu_t *owner, NvHandle h_mem, NvU64 base, NvU64 length,
                         NvU64 offset) {
    host_range_t *r = calloc(1, sizeof(*r));
    NV_STATUS st = NV_OK;
    mc_gpu_slot_t *og;

    if (r == nullptr) {
        return NV_ERR_NO_MEMORY;
    }

    pthread_mutex_lock(&mc__drv.lock);
    og = mc__gpu_of(owner);
    *r = (host_range_t){.base = base,
                        .length = length,
                        .offset = offset,
                        .h_mem = h_mem,
                        .owner = og != nullptr ? (int)(og - mc__drv.gpus) : -1};
    for (int gi = 0; gi < MC_MAX_DEVICES && st == NV_OK; gi++) {
        if (gi != r->owner && mc__drv.gpus[gi].contexts > 0) {
            st = range_share(r, gi);
        }
    }

    if (st != NV_OK) {
        range_unshare_all(r);
        free(r);
    } else {
        r->next = g_host_ranges;
        g_host_ranges = r;
    }

    pthread_mutex_unlock(&mc__drv.lock);
    return st;
}

void mc__host_unshare(NvU64 base) {
    host_range_t **at;
    host_range_t *r;

    pthread_mutex_lock(&mc__drv.lock);
    for (at = &g_host_ranges; *at != nullptr && (*at)->base != base; at = &(*at)->next) {
    }

    r = *at;
    if (r != nullptr) {
        *at = r->next;
        range_unshare_all(r);
    }

    pthread_mutex_unlock(&mc__drv.lock);
    free(r);
}

void mc__host_rehandle(NvU64 base, NvHandle h_mem, NvU64 offset) {
    pthread_mutex_lock(&mc__drv.lock);
    for (host_range_t *r = g_host_ranges; r != nullptr; r = r->next) {
        if (r->base == base) {
            r->h_mem = h_mem;
            r->offset = offset;
        }
    }

    pthread_mutex_unlock(&mc__drv.lock);
}

/* Call with mc__drv.lock held.  A GPU's first context: every host range
 * another GPU's context made is mapped for it.  On failure none is. */
NV_STATUS mc__host_ranges_join(int gi) {
    NV_STATUS st = NV_OK;

    for (host_range_t *r = g_host_ranges; r != nullptr && st == NV_OK; r = r->next) {
        if (r->owner != gi) {
            st = range_share(r, gi);
        }
    }

    if (st != NV_OK) {
        for (host_range_t *r = g_host_ranges; r != nullptr; r = r->next) {
            range_unshare(r, gi);
        }
    }

    return st;
}

/* Call with mc__drv.lock held.  A GPU's last context: its mappings of the other
 * GPUs' host ranges go. */
void mc__host_ranges_leave(int gi) {
    for (host_range_t *r = g_host_ranges; r != nullptr; r = r->next) {
        range_unshare(r, gi);
    }
}
