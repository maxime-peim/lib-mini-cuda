/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_fault_test — a fault passes along the waits between channels.  A channel
 * whose next submission waits on a faulted one never retires it, so its
 * status is the fault's, through a chain of waits.  No GPU: the channels are fakes with a host
 * semaphore and error notifier.
 */

#include "channel/channel.h"
#include "channel/submit.h"
#include "channel/sync.h"

#include <mc/mc.h>

#include <nverror.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int failures;

#define EXPECT(cond, msg)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                                   \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

struct fake {
    mc_channel_t ch;
    uint32_t sema;
    NvNotification notifier;
};

/* A channel that has queued `queued` submissions and retired `retired`. */
static struct fake *fake_new(NvHandle h, uint32_t queued, uint32_t retired) {
    struct fake *f = calloc(1, sizeof(*f));

    if (f == nullptr) {
        exit(1);
    }

    f->ch.h_channel = h;
    f->ch.sema_payload = queued;
    f->sema = retired;
    f->ch.sema_ptr = &f->sema;
    f->ch.error_notifier = &f->notifier;
    return f;
}

static void fault(struct fake *f, NvU32 info32) {
    f->notifier.info32 = info32;
    f->notifier.status = 1;
}

int main(void) {
    struct fake *a = fake_new(1, 1, 0);
    struct fake *b = fake_new(2, 1, 0);
    struct fake *c = fake_new(3, 1, 0);

    EXPECT(mc__channel_fault_status(&b->ch) == MC_OK, "no waits, no fault");

    mc__channel_depend(&b->ch, 1, &a->ch, 1);
    mc__channel_depend(&c->ch, 1, &b->ch, 1);
    EXPECT(mc__channel_fault_status(&c->ch) == MC_OK, "waits on healthy channels");

    fault(a, ROBUST_CHANNEL_FIFO_ERROR_MMU_ERR_FLT);
    EXPECT(mc__channel_fault_status(&a->ch) == MC_EILLEGAL_ADDRESS, "an MMU fault is 700");
    EXPECT(mc__channel_fault_status(&b->ch) == MC_EILLEGAL_ADDRESS, "a wait inherits it");
    EXPECT(mc__channel_fault_status(&c->ch) == MC_EILLEGAL_ADDRESS, "so does a chain of waits");
    EXPECT(mc__channel_wait(&c->ch, 1) == MC_EILLEGAL_ADDRESS, "a wait returns, not hangs");

    /* D retired submission 1, so only submission 2's wait counts, and it
     * waits on a payload of E that retired before E faulted. */
    struct fake *d = fake_new(4, 2, 1);
    struct fake *e = fake_new(5, 3, 2);

    mc__channel_depend(&d->ch, 1, &b->ch, 1);
    mc__channel_depend(&d->ch, 2, &e->ch, 2);
    fault(e, ROBUST_CHANNEL_GR_EXCEPTION);
    EXPECT(mc__channel_fault_status(&e->ch) == MC_ELAUNCH_FAILED, "another error is 719");
    EXPECT(mc__channel_fault_status(&d->ch) == MC_OK,
           "a retired submission's wait and a retired payload do not count");

    free(e);

    /* G is stuck behind F's trap, and faults on its own as well: the trap is
     * the cause. */
    struct fake *f = fake_new(6, 1, 0);
    struct fake *g = fake_new(7, 1, 0);

    mc__channel_depend(&g->ch, 1, &f->ch, 1);
    fault(f, ROBUST_CHANNEL_GR_EXCEPTION);
    fault(g, ROBUST_CHANNEL_FIFO_ERROR_MMU_ERR_FLT);
    EXPECT(mc__channel_fault_status(&g->ch) == MC_ELAUNCH_FAILED,
           "the broken wait's status wins over the channel's own fault");
    free(g);
    free(f);

    /* A chain of event waits across many streams reaches the fault. */
    struct fake *chain[40];

    for (size_t i = 0; i < sizeof(chain) / sizeof(chain[0]); i++) {
        chain[i] = fake_new((NvHandle)(100 + i), 1, 0);
        if (i > 0) {
            mc__channel_depend(&chain[i]->ch, 1, &chain[i - 1]->ch, 1);
        }
    }

    fault(chain[0], ROBUST_CHANNEL_FIFO_ERROR_MMU_ERR_FLT);
    EXPECT(mc__channel_fault_status(&chain[39]->ch) == MC_EILLEGAL_ADDRESS,
           "40 channels down a chain of waits");
    for (size_t i = 0; i < sizeof(chain) / sizeof(chain[0]); i++) {
        free(chain[i]);
    }

    free(b);
    free(c);
    free(d);
    return failures == 0 ? 0 : 1;
}
