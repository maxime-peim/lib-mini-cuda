/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * module/module.h — what mc_fini needs from module/module.c.
 */
#ifndef MC_MODULE_MODULE_H
#define MC_MODULE_MODULE_H

#include "context/context.h"

/* Unload every module still loaded. */
void mc__modules_fini(mc_ctx_t *ctx);

#endif /* MC_MODULE_MODULE_H */
