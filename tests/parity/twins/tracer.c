/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * tracer.c — the driver calls a parity twin makes, for tools/parity.py to
 * compare with libcuda's.
 *
 * Linked into each twin, it defines ioctl, mmap and munmap, so libmc's calls
 * reach it before libc's (the twin links with --export-dynamic), records each
 * one once it has returned, and forwards it to libc's.  Nothing is recorded
 * unless PARITY_TRACE names the file to append to.  One record per line:
 *
 *   ioctl  <ns> <tid> <path> <request> <rc> <errno> <arg hex> <params hex|->
 *   mmap   <ns> <tid> <path|anon> <addr> <length> <prot> <offset>
 *   munmap <ns> <tid> - <addr> <length>
 *   mark   <ns> <tid> <begin|end> <label>
 *
 * Only ioctls on /dev/nvidia* are recorded.  The argument is the struct the
 * request names: its _IOC_SIZE for RM, sizeof its params struct for UVM, whose
 * requests carry no size (an unknown one is recorded empty).  RM_ALLOC and
 * RM_CONTROL also record the parameters their struct points at.
 *
 * Each UVM_MIGRATE is also kept in memory, traced or not, for a twin that
 * reads its stream's semaphore cell (migrate_hook.h).  A twin may place a
 * mapping itself and watch the unmaps (interpose_hook.h).
 */
#define _GNU_SOURCE

#include "interpose_hook.h"
#include "migrate_hook.h"
#include "parity.h"

#include <alloc/alloc_channel.h>
#include <class/cl003e.h>
#include <class/cl0040.h>
#include <class/cl503c.h>
#include <class/cl50a0.h>
#include <class/cl9067.h>
#include <class/cl90f1.h>
#include <class/clc56f.h>
#include <class/clc86f.h>
#include <class/clc96f.h>
#include <nv_escape.h>
#include <nvos.h>
#include <uvm_ioctl.h>
#include <uvm_linux_ioctl.h>

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_out;
static bool g_opened;

/* The trace file, opened on first use; null when not tracing.  Under g_lock.
 * Appended to and flushed by line, so a twin's child process (one that
 * re-executes the twin, or forks) adds its records rather than truncating the
 * parent's or repeating its buffer.  Sections are told apart by thread. */
static FILE *out(void) {
    if (!g_opened) {
        const char *path = getenv("PARITY_TRACE");

        g_opened = true;
        g_out = path != nullptr ? fopen(path, "a") : nullptr;
        if (g_out != nullptr) {
            setvbuf(g_out, nullptr, _IOLBF, 0);
        }
    }

    return g_out;
}

static unsigned long long now_ns(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000000000ULL + (unsigned long long)t.tv_nsec;
}

static void hex(FILE *f, const void *p, size_t n) {
    const unsigned char *b = p;

    if (p == nullptr || n == 0) {
        fputc('-', f);
        return;
    }

    for (size_t i = 0; i < n; i++) {
        fprintf(f, "%02x", b[i]);
    }
}

/* The file `fd` names, or "" when it is not one. */
static void fd_path(int fd, char *path, size_t n) {
    char link[64];
    ssize_t len;

    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    len = readlink(link, path, n - 1);
    path[len > 0 ? len : 0] = '\0';
}

#define UVM_SIZE(name)                                                                             \
    case name:                                                                                     \
        return sizeof(name##_PARAMS);

static size_t uvm_size(unsigned long request) {
    switch (request) {
        UVM_SIZE(UVM_INITIALIZE)
        UVM_SIZE(UVM_MM_INITIALIZE)
        UVM_SIZE(UVM_PAGEABLE_MEM_ACCESS)
        UVM_SIZE(UVM_PAGEABLE_MEM_ACCESS_ON_GPU)
        UVM_SIZE(UVM_REGISTER_GPU)
        UVM_SIZE(UVM_UNREGISTER_GPU)
        UVM_SIZE(UVM_REGISTER_GPU_VASPACE)
        UVM_SIZE(UVM_UNREGISTER_GPU_VASPACE)
        UVM_SIZE(UVM_ENABLE_PEER_ACCESS)
        UVM_SIZE(UVM_DISABLE_PEER_ACCESS)
        UVM_SIZE(UVM_REGISTER_CHANNEL)
        UVM_SIZE(UVM_UNREGISTER_CHANNEL)
        UVM_SIZE(UVM_CREATE_EXTERNAL_RANGE)
        UVM_SIZE(UVM_MAP_EXTERNAL_ALLOCATION)
        UVM_SIZE(UVM_UNMAP_EXTERNAL)
        UVM_SIZE(UVM_FREE)
        UVM_SIZE(UVM_VALIDATE_VA_RANGE)
        UVM_SIZE(UVM_ALLOC_SEMAPHORE_POOL)
        UVM_SIZE(UVM_MIGRATE)
        UVM_SIZE(UVM_ENABLE_READ_DUPLICATION)
        UVM_SIZE(UVM_DISABLE_READ_DUPLICATION)
        UVM_SIZE(UVM_SET_PREFERRED_LOCATION)
        UVM_SIZE(UVM_UNSET_PREFERRED_LOCATION)
        UVM_SIZE(UVM_SET_ACCESSED_BY)
        UVM_SIZE(UVM_UNSET_ACCESSED_BY)
#ifdef UVM_DISCARD
        UVM_SIZE(UVM_DISCARD)
#endif
    default:
        return 0;
    }
}

#undef UVM_SIZE

/* The size of a class's allocation parameters, for an RM_ALLOC that leaves
 * paramsSize 0 and lets RM size them by class, as libmc's do.  Only the
 * classes whose parameters tools/parity_trace.py compares. */
static size_t alloc_params_size(NvU32 hclass) {
    switch (hclass) {
    case NV01_MEMORY_SYSTEM:
    case NV01_MEMORY_LOCAL_USER:
    case NV50_MEMORY_VIRTUAL:
        return sizeof(NV_MEMORY_ALLOCATION_PARAMS);
    case FERMI_CONTEXT_SHARE_A:
        return sizeof(NV_CTXSHARE_ALLOCATION_PARAMETERS);
    case AMPERE_CHANNEL_GPFIFO_A:
    case HOPPER_CHANNEL_GPFIFO_A:
    case BLACKWELL_CHANNEL_GPFIFO_A:
        return sizeof(NV_CHANNEL_ALLOC_PARAMS);
    case NV50_THIRD_PARTY_P2P:
        return sizeof(NV503C_ALLOC_PARAMETERS);
    case FERMI_VASPACE_A:
        return sizeof(NV_VASPACE_ALLOCATION_PARAMETERS);
    default:
        return 0;
    }
}

/* What RM_ALLOC's and RM_CONTROL's struct points at, and how much of it. */
static void rm_params(unsigned nr, const void *arg, size_t size, const void **p, size_t *n) {
    *p = nullptr;
    *n = 0;
    if (nr == NV_ESC_RM_ALLOC && size >= sizeof(NVOS64_PARAMETERS)) {
        const NVOS64_PARAMETERS *a = arg;

        *p = (const void *)(uintptr_t)a->pAllocParms;
        *n = a->paramsSize != 0 ? a->paramsSize : alloc_params_size(a->hClass);
    } else if (nr == NV_ESC_RM_CONTROL && size >= sizeof(NVOS54_PARAMETERS)) {
        const NVOS54_PARAMETERS *c = arg;

        *p = (const void *)(uintptr_t)c->params;
        *n = c->paramsSize;
    }
}

static void record_ioctl(int fd, unsigned long request, const void *arg, int rc, int err) {
    char path[PATH_MAX];
    bool uvm;
    size_t size;
    const void *params;
    size_t params_size;
    FILE *f;

    fd_path(fd, path, sizeof(path));
    if (strncmp(path, "/dev/nvidia", strlen("/dev/nvidia")) != 0) {
        return;
    }

    uvm = strstr(path, "uvm") != nullptr;
    size = uvm ? uvm_size(request) : _IOC_SIZE(request);
    rm_params(uvm ? 0 : _IOC_NR(request), arg, size, &params, &params_size);

    pthread_mutex_lock(&g_lock);
    f = out();
    if (f != nullptr) {
        fprintf(f, "ioctl %llu %d %s 0x%lx %d %d ", now_ns(), gettid(), path, request, rc, err);
        hex(f, arg, size);
        fputc(' ', f);
        hex(f, params, params_size);
        fputc('\n', f);
    }

    pthread_mutex_unlock(&g_lock);
}

static migrate_call_t g_migrates[4096];
static int g_n_migrates;

static void keep_migrate(const UVM_MIGRATE_PARAMS *p) {
    pthread_mutex_lock(&g_lock);
    if (g_n_migrates < (int)(sizeof(g_migrates) / sizeof(g_migrates[0]))) {
        g_migrates[g_n_migrates++] =
            (migrate_call_t){p->semaphoreAddress, p->semaphorePayload, p->rmStatus, gettid()};
    }

    pthread_mutex_unlock(&g_lock);
}

int migrate_count(void) {
    pthread_mutex_lock(&g_lock);
    int n = g_n_migrates;
    pthread_mutex_unlock(&g_lock);
    return n;
}

migrate_call_t migrate_call(int i) {
    pthread_mutex_lock(&g_lock);
    migrate_call_t c = g_migrates[i];
    pthread_mutex_unlock(&g_lock);
    return c;
}

int ioctl(int fd, unsigned long request, ...) {
    static int (*real)(int, unsigned long, void *);
    va_list ap;
    void *arg;
    int rc;
    int err;

    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (real == nullptr) {
        *(void **)&real = dlsym(RTLD_NEXT, "ioctl");
    }

    rc = real(fd, request, arg);
    err = errno;
    record_ioctl(fd, request, arg, rc, rc < 0 ? err : 0);
    if (request == UVM_MIGRATE && arg != nullptr) {
        keep_migrate(arg);
    }

    errno = err;
    return rc;
}

void *(*parity_mmap_hook)(void *addr, size_t length, int prot, int flags, int fd, off_t offset,
                          parity_mmap_fn *real);
void (*parity_munmap_seen)(void *addr, size_t length);

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    static void *(*real)(void *, size_t, int, int, int, off_t);
    char path[PATH_MAX] = "anon";
    void *got;
    int err;
    FILE *f;

    if (real == nullptr) {
        *(void **)&real = dlsym(RTLD_NEXT, "mmap");
    }

    got = parity_mmap_hook != nullptr
              ? parity_mmap_hook(addr, length, prot, flags, fd, offset, real)
              : real(addr, length, prot, flags, fd, offset);
    err = errno;
    if (got != MAP_FAILED) {
        if (fd >= 0 && !(flags & MAP_ANONYMOUS)) {
            fd_path(fd, path, sizeof(path));
        }

        pthread_mutex_lock(&g_lock);
        f = out();
        if (f != nullptr) {
            fprintf(f, "mmap %llu %d %s 0x%llx 0x%zx 0x%x 0x%llx\n", now_ns(), gettid(), path,
                    (unsigned long long)(uintptr_t)got, length, (unsigned)prot,
                    (unsigned long long)offset);
        }

        pthread_mutex_unlock(&g_lock);
    }

    errno = err;
    return got;
}

int munmap(void *addr, size_t length) {
    static int (*real)(void *, size_t);
    int rc;
    int err;
    FILE *f;

    if (real == nullptr) {
        *(void **)&real = dlsym(RTLD_NEXT, "munmap");
    }

    rc = real(addr, length);
    err = errno;
    if (rc == 0) {
        if (parity_munmap_seen != nullptr) {
            parity_munmap_seen(addr, length);
        }

        pthread_mutex_lock(&g_lock);
        f = out();
        if (f != nullptr) {
            fprintf(f, "munmap %llu %d - 0x%llx 0x%zx\n", now_ns(), gettid(),
                    (unsigned long long)(uintptr_t)addr, length);
        }

        pthread_mutex_unlock(&g_lock);
    }

    errno = err;
    return rc;
}

void parity_mark(const char *phase, const char *label) {
    FILE *f;

    pthread_mutex_lock(&g_lock);
    f = out();
    if (f != nullptr) {
        fprintf(f, "mark %llu %d %s %s\n", now_ns(), gettid(), phase, label);
        fflush(f);
    }

    pthread_mutex_unlock(&g_lock);

    /* Under gVisor the sentry logs doorbells but not this trace; an access()
     * of a path that cannot exist puts the mark in its strace, in order with
     * the thread's doorbells, as research's parity.h does. */
    if (getenv("PARITY_SENTRY_MARKS") != nullptr) {
        char path[256];

        snprintf(path, sizeof(path), "/parity-mark/%s/%s", phase, label);
        (void)access(path, F_OK);
    }
}
