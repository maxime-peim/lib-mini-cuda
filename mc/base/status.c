/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * base/status.c — the names of the status codes, for diagnostics.
 */

#include <mc/mc.h>

const char *mc_status_name(mc_status_t status) {
    /* The research paths' statuses (mc_experimental.h), which this file
     * cannot include. */
    if ((int)status == 1000) {
        return "MC_ETIMEOUT";
    }

    if ((int)status == 1002) {
        return "MC_EHANG";
    }

    switch (status) {
    case MC_OK:
        return "MC_OK";
    case MC_EALLOC:
        return "MC_EALLOC";
    case MC_EIOCTL:
        return "MC_EIOCTL";
    case MC_EINVAL:
        return "MC_EINVAL";
    case MC_ENOT_INITIALIZED:
        return "MC_ENOT_INITIALIZED";
    case MC_EDEINITIALIZED:
        return "MC_EDEINITIALIZED";
    case MC_EINTERNAL:
        return "MC_EINTERNAL";
    case MC_EVERSION:
        return "MC_EVERSION";
    case MC_EARCH:
        return "MC_EARCH";
    case MC_EUNSUPPORTED:
        return "MC_EUNSUPPORTED";
    case MC_ENOT_PERMITTED:
        return "MC_ENOT_PERMITTED";
    case MC_EDEVICE:
        return "MC_EDEVICE";
    case MC_ECONTEXT:
        return "MC_ECONTEXT";
    case MC_EHANDLE:
        return "MC_EHANDLE";
    case MC_EILLEGAL_STATE:
        return "MC_EILLEGAL_STATE";
    case MC_ECONTEXT_DESTROYED:
        return "MC_ECONTEXT_DESTROYED";
    case MC_ENOTFOUND:
        return "MC_ENOTFOUND";
    case MC_ENOTREADY:
        return "MC_ENOTREADY";
    case MC_EILLEGAL_ADDRESS:
        return "MC_EILLEGAL_ADDRESS";
    case MC_ELAUNCH_FAILED:
        return "MC_ELAUNCH_FAILED";
    case MC_EHOST_MEMORY_ALREADY_REGISTERED:
        return "MC_EHOST_MEMORY_ALREADY_REGISTERED";
    case MC_EHOST_MEMORY_NOT_REGISTERED:
        return "MC_EHOST_MEMORY_NOT_REGISTERED";
    }

    return "MC_E_UNKNOWN";
}
