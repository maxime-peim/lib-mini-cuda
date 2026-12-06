/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * core/engine.c — which engine libmc drives and at what clocks.
 *
 * Both are libmc's choices built on driver controls, not part of talking to
 * the driver, so they live here rather than in driver/rm.c.
 */
#include "internal/engine.h"

#include "internal/log.h"
#include "internal/rm.h"

#include <nvtypes.h>

#include <class/cl2080_notification.h> /* NV2080_ENGINE_TYPE_COPY */
#include <ctrl/ctrl2080/ctrl2080ce.h>
#include <ctrl/ctrl2080/ctrl2080perf.h>
#include <nvmisc.h>
#include <nvos.h>

#include <stdio.h>

/*
 * Pick a Logical Copy Engine (LCE) whose runlist isn't shared with GR.
 *
 * Hopper exposes several LCEs.  Some (the "GRCEs") share a runlist with
 * the graphics engine; channels on those get misclassified by the
 * upstream runlistId → first-engine lookup, which picks GR first on
 * runlist 0.  UVM_REGISTER_CHANNEL then rejects the channel with
 * NV_ERR_INVALID_OBJECT (0x31).
 *
 * Picking the first sysmem-capable, non-GRCE LCE is what libcuda does on
 * H100 PCIe and keeps the upstream engine-classification path unambiguous.
 * Must be called AFTER allocating the subdevice and BEFORE allocating the TSG
 * (whose engineType we then set to the returned value).  The same value
 * must flow into the CE object alloc too — cross-checked at
 * the TSG engine-Id cross-check in kernel_channel.c.
 *
 * COPY engine IDs are discontinuous after COPY9, so the LCE index must be
 * converted with NV2080_ENGINE_TYPE_COPY() rather than simple addition.
 * Returns the engine type, or (NvU32)-1 if no suitable LCE is present.
 */
NvU32 mc__pick_non_grce_lce(int ctl_fd, NvHandle h_client, NvHandle h_subdevice) {
    NV2080_CTRL_CE_GET_ALL_CAPS_PARAMS caps = {};
    NvU32 lce;
    NvU32 selected_lce = (NvU32)-1;

    if (mc__rm_control(ctl_fd, h_client, h_subdevice, NV2080_CTRL_CMD_CE_GET_ALL_CAPS, &caps,
                       sizeof(caps)) != NV_OK)
        return (NvU32)-1;

    for (lce = 0; lce < NV2080_CTRL_MAX_CES; lce++) {
        NvBool grce;
        NvBool sysmem;
        if (!((caps.present >> lce) & 1))
            continue;
        grce = !!NV2080_CTRL_CE_GET_CAP(caps.capsTbl[lce], NV2080_CTRL_CE_CAPS_CE_GRCE);
        sysmem = !!NV2080_CTRL_CE_GET_CAP(caps.capsTbl[lce], NV2080_CTRL_CE_CAPS_CE_SYSMEM);
        if (!grce && sysmem) {
            selected_lce = lce;
            break;
        }
    }

    if (selected_lce == (NvU32)-1) {
        MC_ERROR_LOG("no sysmem-capable non-GRCE LCE present (present=0x%" NvU64_fmtx ")",
                     caps.present);
        return (NvU32)-1;
    }

    /* Record which engine was chosen and out of what.  The selection depends on
     * the board's copy-engine population, which differs between parts of the
     * same architecture -- an SXM module and a PCIe card do not expose the same
     * LCEs or the same GRCE assignment -- so "which LCE did this host pick" is
     * the first thing worth knowing when a transfer misbehaves on new hardware.
     * Until now this function was silent unless it failed outright. */
    if (mc__debug()) {
        char grce_list[128];
        int n = 0;
        NvU32 i;
        for (i = 0; i < NV2080_CTRL_MAX_CES && n < (int)sizeof(grce_list) - 8; i++) {
            if (!((caps.present >> i) & 1))
                continue;
            n += snprintf(
                grce_list + n, sizeof(grce_list) - (size_t)n, "%u%s%s ", i,
                NV2080_CTRL_CE_GET_CAP(caps.capsTbl[i], NV2080_CTRL_CE_CAPS_CE_GRCE) ? ":grce" : "",
                NV2080_CTRL_CE_GET_CAP(caps.capsTbl[i], NV2080_CTRL_CE_CAPS_CE_SYSMEM) ? ":sysmem"
                                                                                       : "");
        }

        MC_DEBUG_LOG("copy-engine selection: LCE%u (engine_type=0x%x) from present="
                     "0x%" NvU64_fmtx " [ %s]",
                     selected_lce, (unsigned)NV2080_ENGINE_TYPE_COPY(selected_lce), caps.present,
                     grce_list);
    }

    return NV2080_ENGINE_TYPE_COPY(selected_lce);
}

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
 * library works at idle clocks — just slower.
 */
void mc__perf_boost(int ctl_fd, NvHandle client, NvHandle subdevice) {
    NV2080_CTRL_PERF_BOOST_PARAMS boost = {
        .flags = DRF_DEF(2080, _CTRL_PERF_BOOST_FLAGS, _CMD, _BOOST_TO_MAX) |
                 DRF_DEF(2080, _CTRL_PERF_BOOST_FLAGS, _CUDA, _YES),
        .duration = NV2080_CTRL_PERF_BOOST_DURATION_INFINITE,
    };
    if (mc__rm_control(ctl_fd, client, subdevice, NV2080_CTRL_CMD_PERF_BOOST, &boost,
                       sizeof(boost)) != NV_OK)
        MC_ERROR_LOG("perf boost request failed; continuing at default clocks");
}
