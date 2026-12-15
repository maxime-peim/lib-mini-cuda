/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/acquire.c — what takes a GPU beyond mc_driver_init: a context
 * (mc__gpu_acquire, as libcuda's first cuCtxCreate boosts the clocks and
 * registers the VA space with UVM) and a peer link between two GPUs
 * (mc__gpu_peer_link).  Declared in gpu/acquire.h; the process state is
 * gpu/state.h's.
 */

#include "gpu/acquire.h"

#include "base/log.h"
#include "driver/rm.h"
#include "driver/uvm.h"
#include "gpu/host_share.h"
#include "gpu/init.h"
#include "gpu/state.h"

#include <nvtypes.h>

#include <class/cl503b.h> /* NV50_P2P */
#include <ctrl/ctrl2080/ctrl2080perf.h>
#include <nvmisc.h>
#include <nvstatus.h>

#include <pthread.h>

/*
 * Ask the RM to hold the GPU at boost clocks for the life of this
 * client — NV2080_CTRL_CMD_PERF_BOOST on the subdevice, exactly the
 * call libcuda makes once during context creation (snooped on H100:
 * flags=0x12 = CMD_BOOST_TO_MAX | CUDA_YES, duration=INFINITE; the RM
 * clears the boost when the client is freed).
 *
 * Without it the GPU stays at its idle SM clock (345 MHz on H100 PCIe)
 * for a pure-copy workload, and the Copy Engine — clocked from the same
 * domain — moves data at ~2/3 of the PCIe line rate: measured 7.13 ms
 * vs 4.91 ms per 256 MiB D2H, in discrete per-iteration modes.  The
 * copies themselves never pull utilisation high enough for the
 * auto-boost governor to ramp, so the floor is stable, not a warm-up.
 *
 * Best-effort by design: on failure we log and carry on, since the
 * library works at idle clocks — just slower.  `on` false is the clear
 * libcuda's last cuCtxDestroy sends (flags=0x10).
 */
static void perf_boost(int ctl_fd, NvHandle client, NvHandle subdevice, bool on) {
    NV2080_CTRL_PERF_BOOST_PARAMS boost = {
        .flags = (on ? DRF_DEF(2080, _CTRL_PERF_BOOST_FLAGS, _CMD, _BOOST_TO_MAX)
                     : DRF_DEF(2080, _CTRL_PERF_BOOST_FLAGS, _CMD, _CLEAR)) |
                 DRF_DEF(2080, _CTRL_PERF_BOOST_FLAGS, _CUDA, _YES),
        .duration = on ? NV2080_CTRL_PERF_BOOST_DURATION_INFINITE : 0,
    };
    if (mc__rm_control(ctl_fd, client, subdevice, NV2080_CTRL_CMD_PERF_BOOST, &boost,
                       sizeof(boost)) != NV_OK) {
        MC_ERROR_LOG("perf boost request failed; continuing at default clocks");
    }
}

mc_status_t mc__gpu_acquire(int ordinal, const mc_gpu_t **out) {
    mc_status_t st = mc_driver_init(0);
    mc_gpu_slot_t *gpu;

    if (st != MC_OK) {
        return st;
    }

    pthread_mutex_lock(&mc__drv.lock);
    gpu = mc__gpu_at(ordinal);
    if (gpu == nullptr) {
        pthread_mutex_unlock(&mc__drv.lock);
        return MC_EINVAL;
    }

    /* libcuda's first context: the boost, then the VA space to UVM, named
     * through the control fd the client was made on, unless a pool's peer
     * link already registered it. */
    if (gpu->contexts == 0) {
        perf_boost(mc__drv.ctl_fd, mc__drv.client, gpu->h_subdevice, true);
        if (gpu->peer_holds == 0 &&
            mc__uvm_register_gpu_vaspace(mc__drv.uvm_fd, mc__drv.ctl_fd, mc__drv.client,
                                         gpu->inst_uuid, gpu->h_vaspace) != NV_OK) {
            perf_boost(mc__drv.ctl_fd, mc__drv.client, gpu->h_subdevice, false);
            pthread_mutex_unlock(&mc__drv.lock);
            return MC_EIOCTL;
        }

        if (mc__host_ranges_join((int)(gpu - mc__drv.gpus)) != NV_OK) {
            if (gpu->peer_holds == 0) {
                mc__uvm_unregister_gpu_vaspace(mc__drv.uvm_fd, gpu->inst_uuid);
            }

            perf_boost(mc__drv.ctl_fd, mc__drv.client, gpu->h_subdevice, false);
            pthread_mutex_unlock(&mc__drv.lock);
            return MC_EIOCTL;
        }
    }

    gpu->contexts++;
    gpu->lent = mc__gpu_view_of(gpu);
    *out = &gpu->lent;
    pthread_mutex_unlock(&mc__drv.lock);
    return MC_OK;
}

void mc__gpu_release(const mc_gpu_t *lent) {
    mc_gpu_slot_t *gpu = nullptr;

    if (lent == nullptr) {
        return;
    }

    pthread_mutex_lock(&mc__drv.lock);
    gpu = mc__gpu_of(lent);

    if (gpu != nullptr && gpu->contexts > 0 && --gpu->contexts == 0) {
        mc__host_ranges_leave((int)(gpu - mc__drv.gpus));
        perf_boost(mc__drv.ctl_fd, mc__drv.client, gpu->h_subdevice, false);
        if (gpu->peer_holds == 0) {
            mc__uvm_unregister_gpu_vaspace(mc__drv.uvm_fd, gpu->inst_uuid);
        }
    }

    pthread_mutex_unlock(&mc__drv.lock);
}

static NV_STATUS peer_access(const mc_gpu_slot_t *a, const mc_gpu_slot_t *b, bool enable) {
    return enable ? mc__uvm_enable_peer_access(mc__drv.uvm_fd, a->inst_uuid, b->inst_uuid)
                  : mc__uvm_disable_peer_access(mc__drv.uvm_fd, a->inst_uuid, b->inst_uuid);
}

/* The pair `a` and `b` form, whichever order they come in. */
static mc_gpu_pair_t *pair_of(const mc_gpu_slot_t *a, const mc_gpu_slot_t *b) {
    int i = (int)(a - mc__drv.gpus);
    int j = (int)(b - mc__drv.gpus);

    return i < j ? &mc__drv.pairs[i][j] : &mc__drv.pairs[j][i];
}

mc_status_t mc__gpu_peer_link(const mc_gpu_t *owner_view, int ordinal, const mc_gpu_t **out) {
    mc_gpu_slot_t *owner;
    mc_gpu_slot_t *peer;
    mc_gpu_pair_t *pair;
    bool registered = false;

    pthread_mutex_lock(&mc__drv.lock);
    owner = mc__gpu_of(owner_view);
    peer = mc__gpu_at(ordinal);
    if (owner == nullptr || peer == nullptr || peer == owner) {
        pthread_mutex_unlock(&mc__drv.lock);
        return MC_EINVAL;
    }

    pair = pair_of(owner, peer);
    if (pair->links == 0) {
        NV503B_ALLOC_PARAMETERS p2p = {.hSubDevice = owner->h_subdevice,
                                       .hPeerSubDevice = peer->h_subdevice};
        NvHandle h = mc__gpu_take_handle();

        if (peer->contexts == 0 && peer->peer_holds == 0) {
            if (mc__uvm_register_gpu_vaspace(mc__drv.uvm_fd, mc__drv.ctl_fd, mc__drv.client,
                                             peer->inst_uuid, peer->h_vaspace) != NV_OK) {
                pthread_mutex_unlock(&mc__drv.lock);
                return MC_EIOCTL;
            }

            registered = true;
        }

        if (mc__gpu_alloc_as(mc__drv.client, NV50_P2P, &p2p, h) != NV_OK) {
            goto undo_register;
        }

        if (peer_access(peer, owner, true) != NV_OK) {
            mc__rm_free_handle(mc__drv.ctl_fd, mc__drv.client, mc__drv.client, h, "pair_p2p");
            goto undo_register;
        }

        pair->h_p2p = h;
        pair->held = (int)(peer - mc__drv.gpus);
        peer->peer_holds++;
    }

    pair->links++;
    peer->lent = mc__gpu_view_of(peer);
    *out = &peer->lent;
    pthread_mutex_unlock(&mc__drv.lock);
    return MC_OK;

undo_register:
    if (registered) {
        mc__uvm_unregister_gpu_vaspace(mc__drv.uvm_fd, peer->inst_uuid);
    }

    pthread_mutex_unlock(&mc__drv.lock);
    return MC_EIOCTL;
}

void mc__gpu_peer_unlink(const mc_gpu_t *owner_view, const mc_gpu_t *peer_view) {
    mc_gpu_slot_t *owner;
    mc_gpu_slot_t *peer;
    mc_gpu_slot_t *held;
    mc_gpu_pair_t *pair;

    pthread_mutex_lock(&mc__drv.lock);
    owner = mc__gpu_of(owner_view);
    peer = mc__gpu_of(peer_view);
    if (owner == nullptr || peer == nullptr || owner == peer) {
        pthread_mutex_unlock(&mc__drv.lock);
        return;
    }

    pair = pair_of(owner, peer);
    if (pair->links > 0 && --pair->links == 0) {
        held = &mc__drv.gpus[pair->held];
        peer_access(held, held == peer ? owner : peer, false);
        mc__rm_free_handle(mc__drv.ctl_fd, mc__drv.client, mc__drv.client, pair->h_p2p, "pair_p2p");
        pair->h_p2p = 0;
        if (--held->peer_holds == 0 && held->contexts == 0) {
            mc__uvm_unregister_gpu_vaspace(mc__drv.uvm_fd, held->inst_uuid);
        }
    }

    pthread_mutex_unlock(&mc__drv.lock);
}
