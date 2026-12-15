/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * experimental/wait.c — the research paths' synchronous run
 * (experimental/wait.h), on channel/sync.c's limited wait.
 */

#include "experimental/wait.h"

#include "base/limits.h"
#include "channel/submit.h"
#include "channel/sync.h"

#include <mc/mc_experimental.h>

#include <stdint.h>

static_assert(MC__ETIMEOUT == MC_ETIMEOUT, "channel/sync.h's timeout status is MC_ETIMEOUT");

mc_status_t mc__channel_run(mc_channel_t *ch, const uint32_t *end, volatile uint32_t *vf_doorbell) {
    mc_status_t rc = mc__channel_publish(ch, end, vf_doorbell);

    if (rc != MC_OK) {
        return rc;
    }

    return mc__channel_wait_for(ch, ch->sema_payload, MC_TIMEOUT_MS);
}
