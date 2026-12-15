/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_submit_test — the submission ring of channel/submit.c, on every backend
 * in the build: where a submission's bytes go in the pushbuffer ring, the
 * GPFIFO entry and GPPut it produces (one entry, two with an extended base),
 * how the rings wrap, what a publish leaves in USERD and the doorbell, and when
 * mc__channel_begin stops.
 * No GPU: the channel is a fake whose semaphore, USERD and GPFIFO ring are
 * host memory, and the test plays the GPU by advancing the semaphore.
 */

#include "base/limits.h"
#include "channel/channel.h"
#include "channel/submit.h"
#include "hal/arch.h"
#include "hal/registry.h"

#include <mc/mc.h>

#include <nvtypes.h>

#include <class/clc86f.h>
#include <nverror.h>
#include <nvmisc.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int failures;

#define EXPECT(cond, ...)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define SUBMIT_DWORDS (MC_PB_SUBMIT_BYTES / sizeof(uint32_t))

struct fake {
    mc_channel_t ch;
    uint32_t sema;
    uint32_t doorbell;
    NvNotification notifier;
    uint32_t userd[128];
    uint32_t gpfifo[MC_GPFIFO_ENTRIES * 2];
    uint32_t pb[MC_PB_SIZE / sizeof(uint32_t)];
};

/* A channel of `arch` with `done` submissions queued and retired, its
 * pushbuffer at GPU VA `pb_gpu_va`. */
static struct fake *fake_new(const mc_arch_desc_t *arch, uint32_t done, uint64_t pb_gpu_va) {
    struct fake *f = calloc(1, sizeof(*f));

    if (f == nullptr) {
        exit(1);
    }

    f->ch.arch = arch;
    f->ch.h_channel = 0xc0de;
    f->ch.work_submit_token = 0x1234;
    f->ch.sema_payload = done;
    f->sema = done;
    f->ch.sema_ptr = &f->sema;
    f->ch.error_notifier = &f->notifier;
    f->ch.userd_cpu = f->userd;
    f->ch.gpfifo_ring = f->gpfifo;
    f->ch.gpfifo_entries = MC_GPFIFO_ENTRIES;
    f->ch.pb_cpu = f->pb;
    f->ch.pb_gpu_va = pb_gpu_va;
    return f;
}

/* Reserve `reserve` bytes, write `dwords` method dwords, publish (ringing the
 * doorbell when `ring`), then, as the GPU would, retire it when `retire`.
 * False when begin or publish refused. */
static bool submit_bytes(struct fake *f, uint32_t reserve, uint32_t dwords, bool retire, bool ring,
                         uint32_t *out_payload) {
    uint32_t payload = 0;
    uint32_t *pb = mc__channel_begin_bytes(&f->ch, reserve, &payload);

    if (pb == nullptr) {
        return false;
    }

    for (uint32_t i = 0; i < dwords; i++) {
        pb[i] = 0xa5a50000u | i;
    }

    if (mc__channel_publish(&f->ch, pb + dwords, ring ? &f->doorbell : nullptr) != MC_OK) {
        return false;
    }

    if (retire) {
        f->sema = payload;
    }

    *out_payload = payload;
    return true;
}

static bool submit(struct fake *f, uint32_t dwords, bool retire, bool ring, uint32_t *out_payload) {
    return submit_bytes(f, MC_PB_SUBMIT_BYTES, dwords, retire, ring, out_payload);
}

/* The GPFIFO entry at ring index `idx`: the GPU VA and dword count it names. */
static uint64_t entry_va(const struct fake *f, uint32_t idx) {
    return ((uint64_t)DRF_VAL(C86F, _GP_ENTRY1, _GET_HI, f->gpfifo[idx * 2 + 1]) << 32) |
           ((uint64_t)DRF_VAL(C86F, _GP_ENTRY0, _GET, f->gpfifo[idx * 2]) << 2);
}

static uint32_t entry_len(const struct fake *f, uint32_t idx) {
    return DRF_VAL(C86F, _GP_ENTRY1, _LENGTH, f->gpfifo[idx * 2 + 1]);
}

/* A channel's first submission starts the ring, its GPFIFO entry names those
 * bytes' GPU VA and length, a publish leaves GPPut in USERD and the token in
 * the doorbell, and the next submission's bytes follow the first's. */
static void test_one_submission(const mc_arch_desc_t *arch) {
    const uint64_t va = 0x100000000ULL;
    struct fake *f = fake_new(arch, 7, va);
    uint32_t payload = 0;

    EXPECT(submit(f, 12, false, true, &payload) && payload == 8,
           "%s: payload %u after 7, expected 8", arch->name, payload);
    EXPECT(f->pb[0] == 0xa5a50000u && f->pb[11] == 0xa5a5000bu,
           "%s: payload 8's methods are not at the ring's start", arch->name);
    EXPECT(f->ch.gp_put == 1 && arch->ops->userd_get_gpput(f->userd) == 1,
           "%s: GPPut %u, USERD %u, expected 1", arch->name, f->ch.gp_put,
           arch->ops->userd_get_gpput(f->userd));
    EXPECT(entry_va(f, 0) == va, "%s: entry names %#llx, expected %#llx", arch->name,
           (unsigned long long)entry_va(f, 0), (unsigned long long)va);
    EXPECT(entry_len(f, 0) == 12, "%s: entry length %u dwords, expected 12", arch->name,
           entry_len(f, 0));
    EXPECT(f->doorbell == 0x1234, "%s: doorbell %#x, expected the work-submit token", arch->name,
           f->doorbell);
    EXPECT(!mc__channel_retired(&f->ch, payload), "%s: retired before the GPU released it",
           arch->name);
    f->sema = payload;
    EXPECT(mc__channel_retired(&f->ch, payload), "%s: not retired once released", arch->name);
    EXPECT(submit(f, 3, true, true, &payload) && f->pb[12] == 0xa5a50000u &&
               entry_va(f, 1) == va + 48 && entry_len(f, 1) == 3,
           "%s: the second submission does not follow the first's 48 bytes", arch->name);
    free(f);
}

/* A null doorbell arms the channel (USERD GPPut) without ringing it. */
static void test_arm_without_ring(const mc_arch_desc_t *arch) {
    struct fake *f = fake_new(arch, 0, 0x100000000ULL);
    uint32_t payload = 0;

    EXPECT(submit(f, 4, true, false, &payload) && payload == 1, "%s: arming submission failed",
           arch->name);
    EXPECT(arch->ops->userd_get_gpput(f->userd) == 1, "%s: an armed channel's USERD GPPut is %u",
           arch->name, arch->ops->userd_get_gpput(f->userd));
    EXPECT(f->doorbell == 0, "%s: an armed channel's doorbell was written", arch->name);
    free(f);
}

/* Methods must fill 1 to the reserved MC_PB_SUBMIT_BYTES. */
static void test_reserve_bounds(const mc_arch_desc_t *arch) {
    struct fake *f = fake_new(arch, 0, 0x100000000ULL);
    uint32_t payload = 0;
    uint32_t *pb = mc__channel_begin(&f->ch, &payload);

    EXPECT(mc__channel_publish(&f->ch, pb, &f->doorbell) == MC_EINTERNAL,
           "%s: an empty submission was published", arch->name);
    EXPECT(mc__channel_publish(&f->ch, pb + SUBMIT_DWORDS + 1, &f->doorbell) == MC_EINTERNAL,
           "%s: methods past the reservation were published", arch->name);
    EXPECT(f->ch.sema_payload == 0 && f->ch.gp_put == 0,
           "%s: a refused publish moved the payload or GPPut", arch->name);
    EXPECT(mc__channel_publish(&f->ch, pb + SUBMIT_DWORDS, &f->doorbell) == MC_OK,
           "%s: a full reservation was refused", arch->name);
    free(f);
}

/* More submissions than the GPFIFO ring has entries, from near the top of the
 * 32-bit payload counter: GPPut and the payload both wrap, and every entry
 * still names its own bytes.  A pushbuffer at or above 2^40 takes an
 * extended-base entry too, where the class has one. */
static void test_wraps(const mc_arch_desc_t *arch, uint64_t va) {
    const uint32_t start = UINT32_MAX - 100;
    const uint32_t n = MC_GPFIFO_ENTRIES + 37;
    uint32_t per = (va >> 40) != 0 ? 2u : 1u;
    struct fake *f = fake_new(arch, start, va);
    uint32_t last = 0;

    for (uint32_t i = 0; i < n; i++) {
        if (!submit(f, 2, true, true, &last)) {
            EXPECT(false, "%s: submission %u failed", arch->name, i);
            break;
        }
    }

    EXPECT(f->ch.sema_payload == start + n && last == start + n, "%s: payload %u after the wrap",
           arch->name, f->ch.sema_payload);
    EXPECT(f->ch.gp_put == (n * per) % MC_GPFIFO_ENTRIES &&
               arch->ops->userd_get_gpput(f->userd) == f->ch.gp_put,
           "%s: GPPut %u after %u submissions of %u entries", arch->name, f->ch.gp_put, n, per);
    /* The real entry carries bits 0..39 of the bytes' VA; an extended-base
     * entry ahead of it carries the rest.  Each submission took 8 bytes. */
    uint64_t want = va + (uint64_t)(n - 1) * 8;
    uint32_t idx = (f->ch.gp_put + MC_GPFIFO_ENTRIES - 1) % MC_GPFIFO_ENTRIES;
    EXPECT(entry_va(f, idx) == (want & ((1ULL << 40) - 1)),
           "%s: the last entry does not name payload %u's bytes", arch->name, last);
    if (per == 2) {
        uint32_t ext = (idx + MC_GPFIFO_ENTRIES - 1) % MC_GPFIFO_ENTRIES;
        EXPECT(DRF_VAL(C86F, _GP_ENTRY0, _PB_EXTENDED_BASE_OPERAND, f->gpfifo[ext * 2]) ==
                       (want >> 40) &&
                   FLD_TEST_DRF(C86F, _GP_ENTRY1, _OPCODE, _SET_PB_SEGMENT_EXTENDED_BASE,
                                f->gpfifo[ext * 2 + 1]),
               "%s: no extended-base entry ahead of payload %u's", arch->name, last);
    }

    EXPECT(mc__channel_retired(&f->ch, start + 50) && mc__channel_retired(&f->ch, last),
           "%s: retirement does not compare across the wrap", arch->name);
    free(f);
}

/* mc__channel_begin returns at once while fewer than MC_CHANNEL_MAX_INFLIGHT
 * submissions are pending, and nullptr when the ring is full behind a channel
 * that faulted, rather than waiting forever. */
static void test_begin_bounds(const mc_arch_desc_t *arch) {
    struct fake *f = fake_new(arch, 0, 0x100000000ULL);
    uint32_t payload = 0;

    for (uint32_t i = 0; i < MC_CHANNEL_MAX_INFLIGHT; i++) {
        if (!submit(f, 2, false, true, &payload)) {
            EXPECT(false, "%s: in-flight submission %u refused", arch->name, i);
            break;
        }
    }

    f->notifier.info32 = ROBUST_CHANNEL_FIFO_ERROR_MMU_ERR_FLT;
    f->notifier.status = 1;
    EXPECT(mc__channel_begin(&f->ch, &payload) == nullptr,
           "%s: a full ring behind a fault gave a slot", arch->name);
    f->notifier.status = 0;
    f->sema = 1;
    EXPECT(mc__channel_begin(&f->ch, &payload) != nullptr && payload == MC_CHANNEL_MAX_INFLIGHT + 1,
           "%s: one retirement did not free a slot", arch->name);
    free(f);
}

/* The ring by bytes: MC_PB_SIZE / MC_PB_SUBMIT_MAX reservations of the largest
 * size fill it, the next waits (nullptr behind a fault), and once the oldest
 * retires it starts the ring again.  A reservation that would run past the
 * ring's end starts it again too. */
static void test_ring_bytes(const mc_arch_desc_t *arch) {
    const uint64_t va = 0x100000000ULL;
    const uint32_t big = MC_PB_SUBMIT_MAX / sizeof(uint32_t);
    struct fake *f = fake_new(arch, 0, va);
    uint32_t payload = 0;
    uint32_t *pb;

    for (uint32_t i = 0; i < MC_PB_SIZE / MC_PB_SUBMIT_MAX; i++) {
        if (!submit_bytes(f, MC_PB_SUBMIT_MAX, big, false, true, &payload)) {
            EXPECT(false, "%s: reservation %u of a free ring refused", arch->name, i);
            break;
        }
    }

    f->notifier.status = 1;
    EXPECT(mc__channel_begin_bytes(&f->ch, MC_PB_SUBMIT_MAX, &payload) == nullptr,
           "%s: a full byte ring behind a fault gave bytes", arch->name);
    f->notifier.status = 0;
    f->sema = 1;
    pb = mc__channel_begin_bytes(&f->ch, MC_PB_SUBMIT_MAX, &payload);
    EXPECT(pb == f->pb, "%s: the first retirement did not free the ring's start", arch->name);
    free(f);

    /* A reservation that skips the ring's tail with work queued must count
     * the skipped bytes: 4096 bytes 100 before the end start the ring again,
     * over [0, 4096), where the oldest queued submission begins at 4000. */
    f = fake_new(arch, 0, va);
    (void)submit_bytes(f, MC_PB_SUBMIT_BYTES, 1000, true, true, &payload);
    for (uint32_t i = 0; i < 31; i++) {
        (void)submit_bytes(f, MC_PB_SUBMIT_MAX, big, false, true, &payload);
    }

    const uint32_t fill = MC_PB_SIZE - 100 - 4000 - 31 * MC_PB_SUBMIT_MAX;

    EXPECT(submit_bytes(f, fill, fill / 4, false, true, &payload) &&
               f->ch.pb_head == MC_PB_SIZE - 100,
           "%s: the queue before the skip is not where expected", arch->name);
    f->notifier.status = 1;
    EXPECT(mc__channel_begin_bytes(&f->ch, MC_PB_SUBMIT_BYTES, &payload) == nullptr,
           "%s: a skip over the tail overwrote the oldest queued submission", arch->name);
    f->notifier.status = 0;
    f->sema = 2;
    EXPECT(mc__channel_begin_bytes(&f->ch, MC_PB_SUBMIT_BYTES, &payload) == f->pb,
           "%s: the skip did not start the ring again once that submission retired", arch->name);
    free(f);

    f = fake_new(arch, 0, va);
    f->ch.pb_head = MC_PB_SIZE - 100;
    EXPECT(submit_bytes(f, 200, 50, true, true, &payload) && entry_va(f, 0) == va &&
               f->ch.pb_head == MC_PB_SIZE + 200,
           "%s: 200 bytes 100 before the ring's end did not start it again", arch->name);
    free(f);
}

int main(void) {
    size_t n = 0;
    const mc_arch_desc_t *const *all = mc__arch_registry(&n);

    for (size_t i = 0; i < n; i++) {
        const mc_arch_desc_t *a = all[i];

        test_one_submission(a);
        test_arm_without_ring(a);
        test_reserve_bounds(a);
        test_wraps(a, 0x100000000ULL);
        if (a->cap.gpfifo_has_ext_base) {
            test_wraps(a, 0x10100000000ULL);
        }

        test_begin_bounds(a);
        test_ring_bytes(a);
    }

    if (failures) {
        printf("%d submission check(s) failed\n", failures);
        return 1;
    }

    printf("PASS: the submission ring on %zu backend(s)\n", n);
    return 0;
}
