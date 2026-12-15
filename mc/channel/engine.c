/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/engine.c — which engine libmc drives and at what clocks.
 *
 * Both are libmc's choices built on driver controls, not part of talking to
 * the driver, so they live here rather than in driver/rm.c.
 */
#include "channel/engine.h"

#include "base/log.h"
#include "context/context.h"
#include "driver/rm.h"

#include <nvtypes.h>

#include <class/cl2080_notification.h> /* NV2080_ENGINE_TYPE_COPY */
#include <ctrl/ctrl2080/ctrl2080ce.h>
#include <nvmisc.h>
#include <nvos.h>

#include <stdio.h>

static_assert(MC_MAX_COPY_ENGINES == NV2080_CTRL_MAX_CES, "copy-engine table size drifted");

/*
 * List the Logical Copy Engines a channel may run on: present,
 * sysmem-capable, and not a GRCE.
 *
 * Hopper exposes several LCEs.  Some (the "GRCEs") share a runlist with
 * the graphics engine; channels on those get misclassified by the
 * upstream runlistId → first-engine lookup, which picks GR first on
 * runlist 0.  UVM_REGISTER_CHANNEL then rejects the channel with
 * NV_ERR_INVALID_OBJECT (0x31).
 *
 * The first one listed is what libcuda picks on H100 PCIe, and the context's
 * default channel takes it; streams spread over the rest.  Must be called
 * AFTER allocating the subdevice and BEFORE allocating a TSG (whose
 * engineType is the chosen value).  The same value must flow into the CE
 * object alloc too — cross-checked at the TSG engine-Id cross-check in
 * kernel_channel.c.
 *
 * COPY engine IDs are discontinuous after COPY9, so the LCE index must be
 * converted with NV2080_ENGINE_TYPE_COPY() rather than simple addition.
 * Returns how many engine types were written to `out` (at most `max`), or 0
 * if the query failed or no suitable LCE is present.
 */
int mc__list_copy_engines(int ctl_fd, NvHandle h_client, NvHandle h_subdevice, NvU32 *out,
                          int max) {
    NV2080_CTRL_CE_GET_ALL_CAPS_PARAMS caps = {};
    NvU32 lce;
    int count = 0;

    if (mc__rm_control(ctl_fd, h_client, h_subdevice, NV2080_CTRL_CMD_CE_GET_ALL_CAPS, &caps,
                       sizeof(caps)) != NV_OK) {
        return 0;
    }

    for (lce = 0; lce < NV2080_CTRL_MAX_CES && count < max; lce++) {
        if (!((caps.present >> lce) & 1)) {
            continue;
        }

        if (!NV2080_CTRL_CE_GET_CAP(caps.capsTbl[lce], NV2080_CTRL_CE_CAPS_CE_GRCE) &&
            NV2080_CTRL_CE_GET_CAP(caps.capsTbl[lce], NV2080_CTRL_CE_CAPS_CE_SYSMEM)) {
            out[count++] = NV2080_ENGINE_TYPE_COPY(lce);
        }
    }

    if (count == 0) {
        MC_ERROR_LOG("no sysmem-capable non-GRCE LCE present (present=0x%" NvU64_fmtx ")",
                     caps.present);
        return 0;
    }

    /* Record what was chosen and out of what.  The population differs
     * between parts of the same architecture -- an SXM module and a PCIe card
     * do not expose the same LCEs or the same GRCE assignment -- so it is the
     * first thing worth knowing when a transfer misbehaves on new hardware. */
    if (mc__debug()) {
        char grce_list[128];
        int n = 0;
        NvU32 i;
        for (i = 0; i < NV2080_CTRL_MAX_CES && n < (int)sizeof(grce_list) - 8; i++) {
            if (!((caps.present >> i) & 1)) {
                continue;
            }

            n += snprintf(
                grce_list + n, sizeof(grce_list) - (size_t)n, "%u%s%s ", i,
                NV2080_CTRL_CE_GET_CAP(caps.capsTbl[i], NV2080_CTRL_CE_CAPS_CE_GRCE) ? ":grce" : "",
                NV2080_CTRL_CE_GET_CAP(caps.capsTbl[i], NV2080_CTRL_CE_CAPS_CE_SYSMEM) ? ":sysmem"
                                                                                       : "");
        }

        MC_DEBUG_LOG("copy engines: %d usable, first engine_type=0x%x, from present="
                     "0x%" NvU64_fmtx " [ %s]",
                     count, (unsigned)out[0], caps.present, grce_list);
    }

    return count;
}
