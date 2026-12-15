/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * channel/sync.c — the host's wait policy for channels: how long to block for
 * the GPU, when to give up, and how to tell a faulted channel from a slow one.
 * The observations it relies on (retired, faulted) are channel/submit.c's.
 *
 * Every wait here spins for MC_POLL_SPIN_ITERATIONS reads between reads of the
 * clock, so the clock call is not the hot path.  Timeouts count from the last
 * time the semaphore moved, not from the start of the wait.
 */

#include "channel/sync.h"

#include "base/limits.h"
#include "base/log.h"
#include "channel/submit.h"

#include <stdint.h>
#include <time.h>

/* Milliseconds from `from` to `to`, truncated.  Both are CLOCK_MONOTONIC. */
static int64_t elapsed_ms(struct timespec from, struct timespec to) {
    return (to.tv_sec - from.tv_sec) * 1000 + (to.tv_nsec - from.tv_nsec) / 1000000;
}

mc_status_t mc__channel_poll_sema(volatile uint32_t *cell, uint32_t expected, struct timespec t0) {
    struct timespec now;
    while (*cell != expected) {
        volatile int s;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (elapsed_ms(t0, now) > MC_TIMEOUT_MS) {
            return MC__ETIMEOUT;
        }

        for (s = 0; s < MC_POLL_SPIN_ITERATIONS && *cell != expected; s++) {
        }
    }

    return MC_OK;
}

mc_status_t mc__channel_wait_for(const mc_channel_t *ch, uint32_t payload, uint32_t timeout_ms) {
    struct timespec t0;
    struct timespec now;
    uint32_t seen = *ch->sema_ptr;

    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (!mc__channel_retired(ch, payload)) {
        volatile int s;

        for (s = 0; s < MC_POLL_SPIN_ITERATIONS && !mc__channel_retired(ch, payload); s++) {
        }

        mc_status_t broken = mc__channel_fault_status(ch);

        if (broken != MC_OK) {
            if (mc__channel_faulted(ch)) {
                MC_ERROR_LOG("channel 0x%x: the GPU reported an error (info32 0x%x), payload 0x%x "
                             "will not retire",
                             ch->h_channel, ch->error_notifier->info32, payload);
            } else {
                MC_ERROR_LOG("channel 0x%x: waits on a channel that faulted, payload 0x%x will not "
                             "retire",
                             ch->h_channel, payload);
            }

            return broken;
        }

        clock_gettime(CLOCK_MONOTONIC, &now);
        if (*ch->sema_ptr != seen) {
            seen = *ch->sema_ptr;
            t0 = now;
        } else if (timeout_ms != 0 && elapsed_ms(t0, now) > timeout_ms) {
            MC_WARN_LOG("channel 0x%x: payload 0x%x not retired, semaphore stuck at 0x%x",
                        ch->h_channel, payload, seen);
            return MC__ETIMEOUT;
        }
    }

    return MC_OK;
}

mc_status_t mc__channel_wait(const mc_channel_t *ch, uint32_t payload) {
    return mc__channel_wait_for(ch, payload, 0);
}

/* Two ways to observe idleness, because not every channel class offers the
 * first.  Where USERD publishes GPGet, comparing it against GPPut is exact:
 * it reports what PBDMA has actually fetched.  BLACKWELL_CHANNEL_GPFIFO_A
 * publishes no GPGet at all (Nvc96fControl is GPPut-only), so there the
 * release semaphore is the only progress signal available.  That is weaker,
 * since it reports the last *completed* submission rather than the fetch
 * pointer, but enough for "has the work we know about finished". */
void mc__drain_channel(mc_channel_t *ch, long timeout_ms) {
    struct timespec t0;
    struct timespec now;
    uint32_t gpget;

    if (ch == nullptr || ch->userd_cpu == nullptr || ch->arch == nullptr) {
        return;
    }

    if (!ch->arch->ops->userd_try_get_gpget(ch->userd_cpu, &gpget)) {
        /* No GPGet on this class.  Fall back to the release semaphore, which the
         * last submission programmed with ch->sema_payload. */
        if (ch->sema_ptr == nullptr || ch->sema_payload == 0) {
            return;
        }

        clock_gettime(CLOCK_MONOTONIC, &t0);
        if (mc__channel_poll_sema(ch->sema_ptr, ch->sema_payload, t0) != MC_OK) {
            MC_WARN_LOG("mc__drain_channel: semaphore fallback timed out after %ld ms "
                        "(expected 0x%x, saw 0x%x)",
                        timeout_ms, ch->sema_payload, *ch->sema_ptr);
        }

        return;
    }

    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (ch->arch->ops->userd_get_gpput(ch->userd_cpu) != gpget) {
        volatile int s;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (elapsed_ms(t0, now) > timeout_ms) {
            MC_WARN_LOG("mc__drain_channel: timeout after %ld ms (GPPut=0x%x GPGet=0x%x)",
                        (long)elapsed_ms(t0, now), ch->arch->ops->userd_get_gpput(ch->userd_cpu),
                        gpget);
            return;
        }

        for (s = 0; s < MC_POLL_SPIN_ITERATIONS; s++) {
        }

        (void)ch->arch->ops->userd_try_get_gpget(ch->userd_cpu, &gpget);
    }
}
