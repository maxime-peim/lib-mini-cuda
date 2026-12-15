/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 The libmc authors
 * SPDX-License-Identifier: MIT
 *
 * Host-only test of the raw tier (mc/include/mc/mcl.h): the ioctl hook sees
 * and may edit every request, mcl_rm_alloc forwards the caller's handle (0
 * meaning RM picks) and returns RM's, and an adopted session never frees
 * the client it borrowed; NVOS02 allocs pick a handle and step past one
 * already taken; MCL_IOCTL returns a UVM call's rmStatus.  ioctl, open
 * and close are wrapped; no GPU or RM is needed.
 */

#include "wrap.h"

#include <nv-ioctl.h>                     /* NV_ESC_REGISTER_FD */
#include <nv-unix-nvos-params-wrappers.h> /* nv_ioctl_nvos02_parameters_with_fd */
#include <nv_escape.h>
#include <nvos.h>
#include <uvm_ioctl.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/ioctl.h>

#define MCL_ENABLE_UNSTABLE_API 1
#include <mc/mcl.h>

#define RM_PICKED 0xcaf00001u

static int failures;
static int ioctl_calls;
static NVOS64_PARAMETERS seen_alloc;
static NVOS54_PARAMETERS seen_control;
/* NVOS02: how many allocs to refuse as a duplicate name, and what came in */
static int os02_dups;
static NvHandle os02_handles[4];
static int os02_calls;

int __wrap_open(const char *path, int flags, ...) {
    (void)path, (void)flags;
    return 40;
}

int __wrap_close(int fd) {
    (void)fd;
    return 0;
}

/* Print a section's PASS line only if none of its checks failed. */
#define PASS_SINCE(before, msg)                                                                    \
    do {                                                                                           \
        if (failures == (before))                                                                  \
            printf("PASS: %s\n", msg);                                                             \
    } while (0)

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* A fake RM: allocs succeed and pick RM_PICKED when asked to; controls
 * succeed; anything else fails the syscall with ENOTTY. */
int __wrap_ioctl(int fd, unsigned long request, ...) {
    va_list args;
    void *arg;

    (void)fd;
    va_start(args, request);
    arg = va_arg(args, void *);
    va_end(args);
    ioctl_calls++;

    switch (_IOC_NR(request)) {
    case NV_ESC_RM_ALLOC & 0xff: {
        NVOS64_PARAMETERS *p = arg;
        if (p->hObjectNew == 0) {
            p->hObjectNew = RM_PICKED;
        }

        p->status = NV_OK;
        seen_alloc = *p;
        return 0;
    }
    case NV_ESC_REGISTER_FD & 0xff:
        return 0;
    case NV_ESC_RM_ALLOC_MEMORY & 0xff: {
        nv_ioctl_nvos02_parameters_with_fd *p = arg;
        if (os02_calls < 4) {
            os02_handles[os02_calls] = p->params.hObjectNew;
        }

        os02_calls++;
        p->params.status = os02_dups-- > 0 ? NV_ERR_INSERT_DUPLICATE_NAME : NV_OK;
        return 0;
    }
    case UVM_FREE & 0xff:
        if (request != UVM_FREE) {
            break;
        }

        ((UVM_FREE_PARAMS *)arg)->rmStatus = NV_ERR_INVALID_ADDRESS;
        return 0;
    case NV_ESC_RM_CONTROL & 0xff:
        seen_control = *(NVOS54_PARAMETERS *)arg;
        ((NVOS54_PARAMETERS *)arg)->status = NV_OK;
        return 0;
    }

    errno = ENOTTY;
    return -1;
}

struct hook_log {
    int pre;
    int post;
    int post_result;
    int post_errno;
    NvU32 class_seen_post;
};

/* Rewrites every alloc's class before the syscall, and records the rest. */
static void hook(void *user, mcl_ioctl_phase_t phase, int fd, unsigned long request, void *arg,
                 int result) {
    struct hook_log *log = user;

    (void)fd;
    if (phase == MCL_IOCTL_PRE) {
        log->pre++;
        if (_IOC_NR(request) == (NV_ESC_RM_ALLOC & 0xff)) {
            ((NVOS64_PARAMETERS *)arg)->hClass = 0x1234;
        }

        return;
    }

    log->post++;
    log->post_result = result;
    log->post_errno = errno;
    if (_IOC_NR(request) == (NV_ESC_RM_ALLOC & 0xff)) {
        log->class_seen_post = ((NVOS64_PARAMETERS *)arg)->hClass;
    }

    errno = 0; /* mcl_ioctl must hand the caller the syscall's errno */
}

static void test_alloc_handles(mcl_session_t *s) {
    int before = failures;
    NvHandle h = 0;

    EXPECT(mcl_rm_alloc(s, 0xc1, 0x80, nullptr, &h) == NV_OK);
    EXPECT(seen_alloc.hObjectNew == RM_PICKED);
    EXPECT(h == RM_PICKED);
    EXPECT(seen_alloc.hRoot == 0xc1 && seen_alloc.hObjectParent == 0xc1);

    h = 0xbeef;
    EXPECT(mcl_rm_alloc(s, 0xc1, 0x80, nullptr, &h) == NV_OK);
    EXPECT(h == 0xbeef);
    PASS_SINCE(before, "mcl_rm_alloc forwards the handle, 0 lets RM pick");
}

static void test_control(mcl_session_t *s) {
    int before = failures;
    NvU32 params[4] = {};

    EXPECT(mcl_rm_control(s, 0xd0, 0x20800110, params, sizeof(params)) == NV_OK);
    EXPECT(seen_control.hClient == 0xc1 && seen_control.hObject == 0xd0);
    EXPECT(seen_control.cmd == 0x20800110);
    EXPECT(seen_control.paramsSize == sizeof(params));
    EXPECT(seen_control.params == (NvP64)(uintptr_t)params);
    PASS_SINCE(before, "mcl_rm_control forwards client, object, cmd and params");
}

static void test_hook(mcl_session_t *s) {
    int before = failures;
    struct hook_log log = {};
    NvHandle h = 0;
    int r;

    mcl_set_ioctl_hook(hook, &log);
    EXPECT(mcl_rm_alloc(s, 0xc1, 0x80, nullptr, &h) == NV_OK);
    EXPECT(log.pre == 1 && log.post == 1 && log.post_result == 0);
    EXPECT(seen_alloc.hClass == 0x1234); /* the PRE edit reached the driver */
    EXPECT(log.class_seen_post == 0x1234);

    errno = 0;
    r = mcl_ioctl(3, _IO('F', 0x7f), nullptr);
    EXPECT(r == -1 && errno == ENOTTY);
    EXPECT(log.post_result == -1 && log.post_errno == ENOTTY);

    mcl_set_ioctl_hook(nullptr, nullptr);
    EXPECT(mcl_rm_alloc(s, 0xc1, 0x80, nullptr, &h) == NV_OK);
    EXPECT(log.pre == 2 && seen_alloc.hClass == 0x80);
    PASS_SINCE(before, "the ioctl hook sees every call and can edit it");
}

static void test_alloc_memory(mcl_session_t *s) {
    int before = failures;
    NVOS02_PARAMETERS p = {.hObjectParent = 0xd0, .hClass = 0x3e, .limit = 4095};

    os02_calls = 0;
    os02_dups = 1;
    EXPECT(mcl_rm_alloc_memory(s, 0, &p, nullptr) == NV_OK);
    EXPECT(os02_calls == 2);
    EXPECT(os02_handles[0] != 0 && os02_handles[1] != os02_handles[0]);
    EXPECT(p.hObjectNew == os02_handles[1] && p.hRoot == 0xc1);

    /* A handle the caller chose is not swapped for another. */
    os02_calls = 0;
    os02_dups = 1;
    p.hObjectNew = 0xbeef;
    EXPECT(mcl_rm_alloc_memory(s, 0, &p, nullptr) == NV_ERR_INSERT_DUPLICATE_NAME);
    EXPECT(os02_calls == 1 && os02_handles[0] == 0xbeef);
    PASS_SINCE(before, "NVOS02 allocs pick a handle and step past a taken one");
}

static void test_uvm_macro(void) {
    int before = failures;
    UVM_FREE_PARAMS p = {.base = 0x1000};

    EXPECT(MCL_IOCTL(5, UVM_FREE, &p) == NV_ERR_INVALID_ADDRESS);
    EXPECT(MCL_IOCTL(5, UVM_CREATE_EXTERNAL_RANGE, &(UVM_CREATE_EXTERNAL_RANGE_PARAMS){}) ==
           NV_ERR_OPERATING_SYSTEM);
    PASS_SINCE(before, "MCL_IOCTL returns rmStatus, or the syscall's failure");
}

static void test_adopt(void) {
    int before = failures;
    mcl_session_t *s = nullptr;

    EXPECT(mcl_session_adopt(-1, 0xc1, &s) == NV_ERR_INVALID_ARGUMENT);
    EXPECT(mcl_session_adopt(7, 0, &s) == NV_ERR_INVALID_ARGUMENT);
    /* Headers from another release: the structs would not match libmc's. */
    EXPECT(mcl_session_adopt_v("0.0.0", 7, 0xc1, &s) == NV_ERR_NOT_SUPPORTED);
    EXPECT(mcl_session_adopt_v(nullptr, 7, 0xc1, &s) == NV_ERR_NOT_SUPPORTED);
    EXPECT(mcl_session_ctl_fd(nullptr) == -1 && mcl_session_client(nullptr) == 0);
    EXPECT(mcl_session_adopt(7, 0xc1, &s) == NV_OK);
    EXPECT(mcl_session_ctl_fd(s) == 7 && mcl_session_client(s) == 0xc1);

    ioctl_calls = 0;
    mcl_session_close(s);
    EXPECT(ioctl_calls == 0); /* borrowed: the client is not freed */
    PASS_SINCE(before, "adopt checks the caller's headers; closing an adopted "
                       "session leaves the client alone");
}

int main(void) {
    mcl_session_t *s = nullptr;

    if (mcl_session_adopt(7, 0xc1, &s) != NV_OK) {
        return 1;
    }

    test_alloc_handles(s);
    test_control(s);
    test_hook(s);
    test_alloc_memory(s);
    test_uvm_macro();
    mcl_session_close(s);
    test_adopt();
    return failures != 0;
}
