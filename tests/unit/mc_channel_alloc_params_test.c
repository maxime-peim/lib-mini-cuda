/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 The libmc authors
 * SPDX-License-Identifier: MIT
 *
 * Host-only test of the GPFIFO channel allocation parameters across driver
 * releases.  NV_CHANNEL_ALLOC_PARAMS differs between releases (610.43.02 has
 * hHandleVASpace, 595.99.02 does not); mc__rm_alloc_channel() sets the fields it
 * means to and must leave every other byte zero, in particular both VA-space
 * fields, because RM rejects channel-level VA spaces on TSG-parented channels.
 * NV_ESC_RM_ALLOC is wrapped, so neither a GPU nor RM is required.
 */

#include "driver/rm.h"
#include "hal/arch.h"
#include "wrap.h"

#include <alloc/alloc_channel.h>
#include <nv_escape.h>
#include <nvos.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

static int failures;
static int ioctl_calls;
/* What the wrapped ioctl does: succeed, fail with an RM status, or fail the
 * syscall itself. */
static NV_STATUS fake_rm_status = NV_OK;
static int fake_syscall_fails;
static NVOS64_PARAMETERS seen_alloc;
static NV_CHANNEL_ALLOC_PARAMS seen_params;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* The probe result must agree with the headers this test compiles against. */
#if MC_NV_HAVE_CHANNEL_HANDLE_VASPACE
static_assert(offsetof(NV_CHANNEL_ALLOC_PARAMS, hHandleVASpace) >
                  offsetof(NV_CHANNEL_ALLOC_PARAMS, hVASpace),
              "probe says hHandleVASpace exists");
#endif

int __wrap_ioctl(int fd, unsigned long request, ...) {
    NVOS64_PARAMETERS *p;
    va_list args;

    (void)fd;
    ioctl_calls++;
    EXPECT(_IOC_NR(request) == (NV_ESC_RM_ALLOC & 0xff));
    EXPECT(_IOC_SIZE(request) == sizeof(*p));

    va_start(args, request);
    p = va_arg(args, NVOS64_PARAMETERS *);
    va_end(args);
    EXPECT(p != nullptr);
    if (p == nullptr) {
        return -1;
    }

    seen_alloc = *p;
    memcpy(&seen_params, (const void *)(uintptr_t)p->pAllocParms, sizeof(seen_params));
    if (fake_syscall_fails) {
        return -1;
    }

    p->status = fake_rm_status;
    return 0;
}

static void test_channel_params(void) {
    NV_CHANNEL_ALLOC_PARAMS expected;
    NvHandle h = 0;

    const mc_rm_channel_spec_t spec = {
        .h_error = 0x4000,
        .gpfifo_offset = 0x7f0000001000ULL,
        .gpfifo_entries = 512,
        .engine_type = 3,
        .h_userd = 0x3000,
        .userd_offset = 0x8000ULL,
        .h_share = 0x5000,
        .flags = 0x10,
    };

    EXPECT(mc__rm_alloc_channel(7, 0xc86f, 0x1000, 0x2000, &spec, &h) == NV_OK);
    EXPECT(h != 0);
    EXPECT(ioctl_calls == 1);
    EXPECT(seen_alloc.hRoot == 0x1000);
    EXPECT(seen_alloc.hObjectParent == 0x2000);
    EXPECT(seen_alloc.hClass == 0xc86f);

    memset(&expected, 0, sizeof(expected));
    expected.hObjectError = 0x4000;
    expected.gpFifoOffset = 0x7f0000001000ULL;
    expected.gpFifoEntries = 512;
    expected.engineType = 3;
    expected.hUserdMemory[0] = 0x3000;
    expected.userdOffset[0] = 0x8000ULL;
    expected.hContextShare = 0x5000;
    expected.flags = 0x10;

    EXPECT(seen_params.hVASpace == 0);
#if MC_NV_HAVE_CHANNEL_HANDLE_VASPACE
    EXPECT(seen_params.hHandleVASpace == 0);
#endif
    /* Byte-exact: no field this release adds may carry stack garbage. */
    EXPECT(memcmp(&seen_params, &expected, sizeof(expected)) == 0);
    if (!failures) {
        printf("PASS: channel alloc params (NVIDIA %s)\n", MC_NVIDIA_DRIVER_VERSION);
    }
}

/* A failure reaches the caller as RM's own status, or as
 * NV_ERR_OPERATING_SYSTEM when the syscall failed, and leaves the
 * out-parameter untouched. */
static void test_failure_status(void) {
    const mc_rm_channel_spec_t spec = {.gpfifo_entries = 512, .engine_type = 3, .h_userd = 0x3000};
    NvHandle h = 0x1234;

    fake_rm_status = NV_ERR_INVALID_CLASS;
    EXPECT(mc__rm_alloc_channel(7, 0xc86f, 0x1000, 0x2000, &spec, &h) == NV_ERR_INVALID_CLASS);
    EXPECT(h == 0x1234);

    fake_rm_status = NV_OK;
    fake_syscall_fails = 1;
    EXPECT(mc__rm_alloc_channel(7, 0xc86f, 0x1000, 0x2000, &spec, &h) == NV_ERR_OPERATING_SYSTEM);
    EXPECT(h == 0x1234);
    fake_syscall_fails = 0;

    if (!failures) {
        printf("PASS: driver failures surface as NV_STATUS\n");
    }
}

int main(void) {
    test_channel_params();
    test_failure_status();
    return failures ? 1 : 0;
}
