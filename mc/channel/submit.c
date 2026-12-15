/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/submit.c — submitting a pushbuffer segment to a channel: reserve it,
 * write its GPFIFO entry, advance GPPut, ring the doorbell.  Also the two
 * observations of a channel's progress that every caller needs, whether a
 * submission has retired and whether the channel has faulted.
 *
 * Waiting is channel/sync.c's; this file only produces and reads the state.
 */

#define _GNU_SOURCE
#include "channel/submit.h"

#include "base/log.h"
#include "channel/sync.h"
#include "context/context.h"
#include "hal/arch.h"
#include "hal/methods.h"

#include <nvtypes.h>

#include <nverror.h>

#include <emmintrin.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Submit work to the GPU.  TWO writes are required on Hopper, in order:
 *
 *   1. Advance GPPut in USERD.  PBDMA reads GPPut (not continuously —
 *      only when the channel is scheduled onto it) to learn how many
 *      GPFIFO entries are pending.  Writing GPPut makes the new entries
 *      officially "submitted" but does not wake up the GPU on its own.
 *
 *   2. Write the channel's work-submit-token to the VF doorbell
 *      (NV_VIRTUAL_FUNCTION_DOORBELL = 0x30090 *relative to the VF
 *      register block*, not to BAR0 — on bare metal the same register
 *      is at BAR0 + 0xBB0090; reached here at +0x90 inside the
 *      USERMODE mapping — see lay.vf_doorbell_offset in hal/arch.h).  This
 *      is the actual wake-up signal: the host scheduler looks up the
 *      channel by token, verifies it's on the runlist, and forwards a
 *      notification to PBDMA.
 *
 * Writing only (1) hangs — GPPut advances but PBDMA is asleep and never
 * wakes.  Writing only (2) dispatches PBDMA to read GPPut and find no
 * new work, wasting a cycle.  Both writes are mandatory, in this order.
 *
 * On x86 both are Write-Combine stores; the sfences flush WC buffers so
 * the GPU observes the writes in causal order.
 */
void mc__ring_doorbell(const mc_arch_desc_t *arch, void *userd, uint32_t new_gp_put,
                       volatile uint32_t *vf_doorbell, uint32_t work_submit_token) {
    arch->ops->userd_set_gpput(userd, new_gp_put);
    _mm_sfence();
    *vf_doorbell = work_submit_token;
    _mm_sfence();
}

/* True once the channel's semaphore has reached `payload`.  Payloads are
 * compared circularly, so the 32-bit counter may wrap. */
bool mc__channel_retired(const mc_channel_t *ch, uint32_t payload) {
    return (int32_t)(*ch->sema_ptr - payload) >= 0;
}

bool mc__channel_faulted(const mc_channel_t *ch) {
    return ch->error_notifier != nullptr && ch->error_notifier->status != 0;
}

/* How many channels a chain of waits is followed through.  The waits of
 * unretired submissions form no cycle (each names earlier-queued work), so a
 * chain is at most as long as there are channels; running out means a bug, and
 * reports MC_EINTERNAL rather than a wait that never ends. */
#define MC_DEP_DEPTH 1024

static mc_status_t fault_status(const mc_channel_t *ch, int depth) {
    uint32_t queued = __atomic_load_n(&ch->sema_payload, __ATOMIC_ACQUIRE);
    uint32_t next = *ch->sema_ptr + 1;
    uint32_t slot = next % MC_CHANNEL_SLOTS;

    /* Only the next submission can be waiting: the ones after it queue
     * behind it.  A broken wait comes before the channel's own fault: the
     * submission ran nothing past it, so a fault of its own comes from that
     * wait. */
    if (depth == 0) {
        return MC_EINTERNAL;
    }

    if ((int32_t)(queued - next) >= 0) {
        for (uint8_t i = 0; i < ch->n_deps[slot]; i++) {
            const mc_channel_t *on = ch->deps[slot][i].on;
            mc_status_t st = mc__channel_retired(on, ch->deps[slot][i].payload)
                                 ? MC_OK
                                 : fault_status(on, depth - 1);

            if (st != MC_OK) {
                return st;
            }
        }
    }

    if (mc__channel_faulted(ch)) {
        return ch->error_notifier->info32 == ROBUST_CHANNEL_FIFO_ERROR_MMU_ERR_FLT
                   ? MC_EILLEGAL_ADDRESS
                   : MC_ELAUNCH_FAILED;
    }

    return MC_OK;
}

mc_status_t mc__channel_fault_status(const mc_channel_t *ch) {
    return fault_status(ch, MC_DEP_DEPTH);
}

void mc__channel_depend(mc_channel_t *ch, uint32_t payload, const mc_channel_t *on,
                        uint32_t on_payload) {
    uint32_t slot = payload % MC_CHANNEL_SLOTS;

    MC_CHECK(ch->n_deps[slot] < MC_CHANNEL_MAX_DEPS,
             "channel 0x%x: too many waits in one submission", ch->h_channel);
    ch->deps[slot][ch->n_deps[slot]++] = (typeof(ch->deps[0][0])){on, on_payload};
}

uint32_t *mc__channel_begin_bytes(mc_channel_t *ch, uint32_t bytes, uint32_t *out_payload) {
    uint32_t payload = ch->sema_payload + 1;
    uint64_t start;

    MC_CHECK(bytes != 0 && bytes <= MC_PB_SUBMIT_MAX, "channel 0x%x: %u-byte reservation",
             ch->h_channel, bytes);

    /* The submission slot this one takes was last used MC_CHANNEL_SLOTS
     * submissions ago; bounding the queue one below that frees it, and keeps
     * the GPFIFO ring from filling. */
    if (mc__channel_wait(ch, payload - MC_CHANNEL_MAX_INFLIGHT) != MC_OK) {
        return nullptr;
    }

    /* The bytes go after the last submission's, or at the ring's start when
     * they would run past its end; the queued submissions hold the bytes from
     * the oldest one's start, so wait for retirements until they leave room. */
    for (;;) {
        uint32_t off = (uint32_t)(ch->pb_head % MC_PB_SIZE);
        uint32_t done = *ch->sema_ptr;

        start = off + bytes > MC_PB_SIZE ? ch->pb_head + (MC_PB_SIZE - off) : ch->pb_head;
        if ((int32_t)(ch->sema_payload - done) <= 0 ||
            start + bytes - ch->pb_start[(done + 1) % MC_CHANNEL_SLOTS] <= MC_PB_SIZE) {
            break;
        }

        if (mc__channel_wait(ch, done + 1) != MC_OK) {
            return nullptr;
        }
    }

    ch->n_deps[payload % MC_CHANNEL_SLOTS] = 0;
    ch->pb_open = start;
    ch->pb_open_bytes = bytes;
    *out_payload = payload;
    return ch->pb_cpu + (start % MC_PB_SIZE) / sizeof(uint32_t);
}

uint32_t *mc__channel_begin(mc_channel_t *ch, uint32_t *out_payload) {
    return mc__channel_begin_bytes(ch, MC_PB_SUBMIT_BYTES, out_payload);
}

mc_status_t mc__channel_publish(mc_channel_t *ch, const uint32_t *end,
                                volatile uint32_t *vf_doorbell) {
    uint32_t payload = ch->sema_payload + 1;
    uint32_t offset = (uint32_t)(ch->pb_open % MC_PB_SIZE);
    uint32_t bytes = (uint32_t)((const uint8_t *)end - ((const uint8_t *)ch->pb_cpu + offset));
    uint32_t entries;

    if (bytes == 0 || bytes > ch->pb_open_bytes) {
        MC_ERROR_LOG("channel 0x%x: %u method bytes do not fit the %u reserved", ch->h_channel,
                     bytes, ch->pb_open_bytes);
        return MC_EINTERNAL;
    }

    /* Producer-side fence: the methods must reach memory before PBDMA can
     * fetch the GPFIFO entry that points at them. */
    _mm_sfence();
    entries = mc__write_gp_entry(ch->arch, ch->gpfifo_ring, ch->gp_put, ch->gpfifo_entries,
                                 ch->pb_gpu_va, offset, bytes);
    if (entries == 0) {
        return MC_EINTERNAL;
    }

    ch->pb_start[payload % MC_CHANNEL_SLOTS] = ch->pb_open;
    ch->pb_head = ch->pb_open + bytes;

    /* GPPut is a ring index, not a counter (UVM does the same in
     * uvm_channel.c). */
    ch->gp_put = (ch->gp_put + entries) % ch->gpfifo_entries;
    /* Release: a reader that sees the payload also sees its waits
     * (mc__channel_depend), which the prefetch worker reads. */
    __atomic_store_n(&ch->sema_payload, payload, __ATOMIC_RELEASE);

    if (vf_doorbell != nullptr) {
        mc__ring_doorbell(ch->arch, ch->userd_cpu, ch->gp_put, vf_doorbell, ch->work_submit_token);
    } else {
        /* Armed but not rung: another agent writes the doorbell. */
        ch->arch->ops->userd_set_gpput(ch->userd_cpu, ch->gp_put);
        _mm_sfence();
    }

    return MC_OK;
}
