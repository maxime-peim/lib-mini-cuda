/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * gpu/vaspace.c — the process-wide VA pool and the device windows.
 *
 * The VA pool is a PROT_NONE anonymous reservation at MC_VA_POOL_BASE, sized by
 * mc_driver_init (MC_VA_POOL_BYTES), that every CPU-aliased allocation lands inside,
 * so GPU VA == CPU VA (Paper Finding 1).
 * mc__va_pool_reserve hands out sub-windows; mc__rm_alloc_sysmem_at and
 * mc__rm_map_memory_at MAP_FIXED into them, and mc__uvm_map_buffer_range_at is then
 * given the same address as the GPU VA.  The kernel-side doorbell watchpoint depends
 * on that identity, and so does the GPU itself: a UVM-mapped CPU-aliased buffer whose
 * GPU VA differs from its CPU VA wedged the GPU about a quarter of the time on H100
 * PCIe (libcuda-research docs/findings.md, "Paper-F1 VA identity").
 *
 * Device windows (mc__va_window_*) are outside the pool: the kernel places them,
 * and a kernel-placed window is over-reserved and trimmed to its alignment.  The
 * research paths' carrier VA spaces are experimental/carrier_vas.c's.
 */

#define _GNU_SOURCE
#include "gpu/vaspace.h"

#include "base/limits.h"
#include "base/log.h"
#include "base/page.h"

#include <nvtypes.h>

#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* ── VA pool (process-global) ──────────────────────────────────────────────
 *
 * libcuda's strace shows an up-front `mmap(0x200000000, 4 GiB, PROT_NONE,
 * MAP_ANONYMOUS)` reservation, followed by MAP_FIXED re-mappings of
 * file-backed RM memory into sub-windows, then UVM_CREATE_EXTERNAL_RANGE at those
 * same addresses.  That keeps GPU VA == user VA for every UVM-mapped allocation.
 * The pool reproduces the layout: mc__rm_alloc_sysmem_at, mc__rm_map_memory_at and
 * mc__uvm_map_buffer_range_at take a caller-supplied target VA, so the mapping
 * lands in the pool directly, with no mremap step and no stale tracker entries.
 * mc_malloc_device skips the pool (no CPU alias).
 *
 * The pool is process-global and reference-counted: each successful
 * mc__va_pool_init takes a reference and mc__va_pool_fini drops one.  The last
 * release unmaps the window, so a later mc_init starts from a fresh pool rather than
 * wherever the cursor stopped.
 *
 * Contexts are driven from different threads at once, so the pool takes its own
 * lock: not mc__state_lock, which some callers already hold.
 *
 * A released reservation is a hole the next reservation that fits takes, the
 * lowest first; a hole reaching the cursor moves the cursor back.  libcuda gives
 * a context made after another was destroyed the destroyed one's addresses, every
 * time (libcuda-research init/ctx_reuse, A2, 615.71.09): with the same requests in
 * the same order, lowest-fit does the same.
 */
#define VA_POOL_HOLES 64

static struct {
    NvU64 base;
    NvU64 end;
    NvU64 cursor;
    int refs;

    struct {
        NvU64 base;
        NvU64 size;
    } hole[VA_POOL_HOLES]; /* by address, none adjacent */

    int n_holes;
} g_va_pool;

static pthread_mutex_t g_va_pool_lock = PTHREAD_MUTEX_INITIALIZER;

/* Reserve the `bytes`-long PROT_NONE window at MC_VA_POOL_BASE.  The first reference
 * sets its size; a later one only takes a reference.  If ASLR placed something
 * else there, mmap returns another address, and we fail with a hint to disable ASLR:
 * the pool's addresses are the design, so there is no fallback. */
int mc__va_pool_init(NvU64 bytes) {
    void *got;
    int rc = 0;

    pthread_mutex_lock(&g_va_pool_lock);
    if (g_va_pool.refs > 0) {
        g_va_pool.refs++;
        goto out;
    }

    got = mmap((void *)(uintptr_t)MC_VA_POOL_BASE, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS,
               -1, 0);
    if (got != (void *)(uintptr_t)MC_VA_POOL_BASE) {
        MC_ERROR_LOG("mc__va_pool_init: mmap(%#llx, %#llx) got %p — ASLR collision? "
                     "Disable with `sudo sysctl -w kernel.randomize_va_space=0`.",
                     (unsigned long long)MC_VA_POOL_BASE, (unsigned long long)bytes, got);
        rc = -1;
        goto out;
    }

    g_va_pool.base = MC_VA_POOL_BASE;
    g_va_pool.end = MC_VA_POOL_BASE + bytes;
    g_va_pool.cursor = MC_VA_POOL_BASE;
    g_va_pool.refs = 1;
out:
    pthread_mutex_unlock(&g_va_pool_lock);
    return rc;
}

/* Drop one mc__va_pool_init reference.  The last one unmaps the whole window,
 * which also tears down anything a caller left mapped inside it. */
void mc__va_pool_fini(void) {
    pthread_mutex_lock(&g_va_pool_lock);
    if (g_va_pool.refs > 0 && --g_va_pool.refs == 0) {
        munmap((void *)(uintptr_t)g_va_pool.base, g_va_pool.end - g_va_pool.base);
        memset(&g_va_pool, 0, sizeof(g_va_pool));
    }

    pthread_mutex_unlock(&g_va_pool_lock);
}

NvU64 mc__va_pool_end(void) {
    NvU64 end;

    pthread_mutex_lock(&g_va_pool_lock);
    end = g_va_pool.refs > 0 ? g_va_pool.end : 0;
    pthread_mutex_unlock(&g_va_pool_lock);
    return end;
}

/* Give [va, va + size) back to the pool, under the lock: merged with the holes
 * beside it, and into the cursor when it ends there.  False, keeping nothing,
 * for a range not handed out (outside the pool or off the 2 MiB grid) or already
 * back (released twice), or when no hole is left. */
static bool add_hole(NvU64 va, NvU64 size) {
    int i = 0;

    if (va < g_va_pool.base || va + size > g_va_pool.cursor ||
        (va - g_va_pool.base) % MC_VA_POOL_ALIGN_BYTES != 0) {
        return false; /* never handed out, or already back past the cursor */
    }

    while (i < g_va_pool.n_holes && g_va_pool.hole[i].base < va) {
        i++;
    }

    if ((i > 0 && g_va_pool.hole[i - 1].base + g_va_pool.hole[i - 1].size > va) ||
        (i < g_va_pool.n_holes && va + size > g_va_pool.hole[i].base)) {
        return false;
    }

    if (i > 0 && g_va_pool.hole[i - 1].base + g_va_pool.hole[i - 1].size == va) {
        i--;
        g_va_pool.hole[i].size += size;
    } else if (i < g_va_pool.n_holes && va + size == g_va_pool.hole[i].base) {
        g_va_pool.hole[i].base = va; /* grows the hole above down: no new entry */
        g_va_pool.hole[i].size += size;
    } else {
        if (g_va_pool.n_holes == VA_POOL_HOLES) {
            return false;
        }

        memmove(&g_va_pool.hole[i + 1], &g_va_pool.hole[i],
                (size_t)(g_va_pool.n_holes - i) * sizeof(g_va_pool.hole[0]));
        g_va_pool.hole[i].base = va;
        g_va_pool.hole[i].size = size;
        g_va_pool.n_holes++;
    }

    if (i + 1 < g_va_pool.n_holes &&
        g_va_pool.hole[i].base + g_va_pool.hole[i].size == g_va_pool.hole[i + 1].base) {
        g_va_pool.hole[i].size += g_va_pool.hole[i + 1].size;
        memmove(&g_va_pool.hole[i + 1], &g_va_pool.hole[i + 2],
                (size_t)(g_va_pool.n_holes - i - 2) * sizeof(g_va_pool.hole[0]));
        g_va_pool.n_holes--;
    }

    if (g_va_pool.hole[i].base + g_va_pool.hole[i].size == g_va_pool.cursor) {
        g_va_pool.cursor = g_va_pool.hole[i].base;
        g_va_pool.n_holes--;
    }

    return true;
}

/* The lowest hole of at least `size` bytes, taken from its start; 0 if none. */
static NvU64 take_hole(NvU64 size) {
    for (int i = 0; i < g_va_pool.n_holes; i++) {
        NvU64 base = g_va_pool.hole[i].base;

        if (g_va_pool.hole[i].size < size) {
            continue;
        }

        g_va_pool.hole[i].base += size;
        g_va_pool.hole[i].size -= size;
        if (g_va_pool.hole[i].size == 0) {
            memmove(&g_va_pool.hole[i], &g_va_pool.hole[i + 1],
                    (size_t)(g_va_pool.n_holes - i - 1) * sizeof(g_va_pool.hole[0]));
            g_va_pool.n_holes--;
        }

        return base;
    }

    return 0;
}

/* Replace [ptr, ptr + size) with a fresh PROT_NONE mapping, which drops whatever
 * was there.  False if the mapping fails; errno then says why. */
static bool remap_none(void *ptr, NvU64 size) {
    return mmap(ptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED;
}

static void release_slot(NvU64 va, NvU64 size);

void mc__va_pool_unmap(void *ptr, NvU64 size) {
    NvU64 va = (NvU64)(uintptr_t)ptr;
    bool in_pool;

    if (ptr == nullptr || size == 0) {
        return;
    }

    pthread_mutex_lock(&g_va_pool_lock);
    in_pool = g_va_pool.refs > 0 && va >= g_va_pool.base && va + size <= g_va_pool.end;
    pthread_mutex_unlock(&g_va_pool_lock);
    if (in_pool) {
        NvU64 aligned = mc__align_up(size, MC_VA_POOL_ALIGN_BYTES);
        bool kept;

        if (!remap_none(ptr, aligned)) {
            /* Whatever is still mapped there must not be handed out again. */
            MC_WARN_LOG("mc__va_pool_unmap(%p, %#llx): %s", ptr, (unsigned long long)size,
                        strerror(errno));
            return;
        }

        pthread_mutex_lock(&g_va_pool_lock);
        kept = g_va_pool.refs > 0 && add_hole(va, aligned);
        pthread_mutex_unlock(&g_va_pool_lock);
        if (!kept) {
            MC_WARN_LOG(
                "mc__va_pool_unmap(%p, %#llx): not reusable (not handed out, released twice, or %d "
                "holes already)",
                ptr, (unsigned long long)size, VA_POOL_HOLES);
        }

        return;
    }

    release_slot(va, size);
    munmap(ptr, size);
}

/* Reserve a chunk inside the pool, rounded up to 2 MiB: Hopper's UVM big-page size,
 * so one big-page mapping covers each reservation with no sub-page edge cases.
 * Returns the base CPU VA, which is also the GPU VA once UVM maps it, or nullptr if
 * the pool is exhausted. */
/* mc__va_pool_reserve without its log: the caller decides whether a full pool is an error. */
static void *pool_take(NvU64 size, const char *label, bool log) {
    NvU64 align = MC_VA_POOL_ALIGN_BYTES;
    NvU64 aligned_size = mc__align_up(size, align);
    NvU64 base;

    pthread_mutex_lock(&g_va_pool_lock);
    base = g_va_pool.refs > 0 ? take_hole(aligned_size) : 0;
    if (base != 0) {
        pthread_mutex_unlock(&g_va_pool_lock);
        MC_DEBUG_LOG("mc__va_pool_reserve(%s): %#llx..%#llx, reused", label,
                     (unsigned long long)base, (unsigned long long)(base + aligned_size));
        return (void *)(uintptr_t)base;
    }

    base = mc__align_up(g_va_pool.cursor, align);
    if (g_va_pool.refs <= 0 || base + aligned_size > g_va_pool.end) {
        pthread_mutex_unlock(&g_va_pool_lock);
        if (log) {
            MC_ERROR_LOG("mc__va_pool_reserve(%s, size=%#llx): pool exhausted", label,
                         (unsigned long long)size);
        }

        return nullptr;
    }

    g_va_pool.cursor = base + aligned_size;
    pthread_mutex_unlock(&g_va_pool_lock);
    MC_DEBUG_LOG("mc__va_pool_reserve(%s): %#llx..%#llx", label, (unsigned long long)base,
                 (unsigned long long)(base + aligned_size));
    return (void *)(uintptr_t)base;
}

void *mc__va_pool_reserve(NvU64 size, const char *label) {
    return pool_take(size, label, true);
}

/* libcuda's overflow slots for a stream alias once the pool is full, the same for 2 GiB
 * and 4 GiB blocks (cards/stream/cuStreamWriteValue.md in libcuda-research, measured): the first
 * overflow block takes 0x100000000, the next 0x500000000.  Both are below 2^40, which the
 * channel's 40-bit semaphore address field needs: a kernel-placed mapping above it would be
 * written to the wrong address. */
static const NvU64 alias_slot[] = {0x100000000ULL, 0x500000000ULL};

/* The bytes of the overflow block that holds each slot, 0 when it is free (under the pool lock):
 * libcuda knows which slot is taken and makes no call for it, so libmc does not probe one. */
static NvU64 slot_bytes[sizeof(alias_slot) / sizeof(alias_slot[0])];

/* A PROT_NONE mapping of `bytes` in slot `i`, nullptr when the slot is held, when the range
 * would overlap the pool, or when it is not below 2^40.  The kernel uses the hint or refuses it. */
static void *map_slot(size_t i, NvU64 bytes) {
    NvU64 at = alias_slot[i];
    NvU64 end = at + bytes;
    NvU64 pool_end = mc__va_pool_end();
    void *want = (void *)(uintptr_t)at;
    void *got;

    if (end > (1ULL << 40) || (end > MC_VA_POOL_BASE && at < pool_end)) {
        return nullptr;
    }

    pthread_mutex_lock(&g_va_pool_lock);
    if (slot_bytes[i] != 0) {
        pthread_mutex_unlock(&g_va_pool_lock);
        return nullptr;
    }

    slot_bytes[i] = bytes;
    pthread_mutex_unlock(&g_va_pool_lock);

    got = mmap(want, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (got != want) {
        if (got != MAP_FAILED) {
            munmap(got, bytes);
        }

        pthread_mutex_lock(&g_va_pool_lock);
        slot_bytes[i] = 0;
        pthread_mutex_unlock(&g_va_pool_lock);
        return nullptr;
    }

    return got;
}

/* Free the slot a released overflow block held, if it held one. */
static void release_slot(NvU64 va, NvU64 size) {
    pthread_mutex_lock(&g_va_pool_lock);
    for (size_t i = 0; i < sizeof(alias_slot) / sizeof(alias_slot[0]); i++) {
        if (alias_slot[i] == va && slot_bytes[i] == size) {
            slot_bytes[i] = 0;
        }
    }

    pthread_mutex_unlock(&g_va_pool_lock);
}

/* A stream alias's VA: a pool reservation, or once the pool is full the first of libcuda's
 * overflow slots that is free.  mc__va_pool_unmap releases the mapping with munmap, as it
 * does any range outside the pool.  Nullptr, logged, when neither can be had. */
void *mc__va_alias_reserve(NvU64 size, const char *label) {
    NvU64 bytes = mc__align_up(size, MC_VA_POOL_ALIGN_BYTES);
    void *base = pool_take(bytes, label, false);

    if (base != nullptr) {
        return base;
    }

    for (size_t i = 0; i < sizeof(alias_slot) / sizeof(alias_slot[0]); i++) {
        void *got = map_slot(i, bytes);

        if (got != nullptr) {
            return got;
        }
    }

    MC_ERROR_LOG("mc__va_alias_reserve(%s, %#llx): the pool and the overflow slots are full", label,
                 (unsigned long long)bytes);
    return nullptr;
}

/* ── Device windows ───────────────────────────────────────────────────────── */

/* Device-block windows.  The kernel places a mapping only to page alignment, so a
 * kernel-chosen window is over-reserved and trimmed to the alignment, as libcuda
 * does. */
NvU64 mc__va_window_reserve(NvU64 size, NvU64 hint, NvU64 align) {
    NvU64 page = mc__page_bytes();
    NvU64 span;
    NvU64 start;
    NvU64 base;
    void *got;

    if (hint != 0) {
        got = mmap((void *)(uintptr_t)hint, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (got == (void *)(uintptr_t)hint) {
            return hint;
        }

        if (got != MAP_FAILED) {
            munmap(got, size);
        }
    }

    span = size + align - page;
    got = mmap(nullptr, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (got == MAP_FAILED) {
        MC_ERROR_LOG("mc__va_window_reserve(%#llx): %s", (unsigned long long)size, strerror(errno));
        return 0;
    }

    start = (NvU64)(uintptr_t)got;
    base = mc__align_up(start, align);
    if (base > start) {
        munmap(got, base - start);
    }

    if (start + span > base + size) {
        munmap((void *)(uintptr_t)(base + size), start + span - (base + size));
    }

    return base;
}

void mc__va_window_release(NvU64 base, NvU64 size) {
    if (base != 0) {
        munmap((void *)(uintptr_t)base, size);
    }
}

bool mc__va_window_back(NvU64 va, NvU64 size, int fd) {
    void *want = (void *)(uintptr_t)va;
    int flags = MAP_SHARED | MAP_FIXED | (fd < 0 ? MAP_ANONYMOUS : 0);

    if (mmap(want, size, PROT_READ | PROT_WRITE, flags, fd, fd < 0 ? 0 : (off_t)va) == MAP_FAILED) {
        MC_ERROR_LOG("mc__va_window_back(%#llx, %#llx): %s", (unsigned long long)va,
                     (unsigned long long)size, strerror(errno));
        return false;
    }

    return true;
}

void mc__va_window_unback(NvU64 va, NvU64 size) {
    if (!remap_none((void *)(uintptr_t)va, size)) {
        MC_WARN_LOG("mc__va_window_unback(%#llx, %#llx): %s", (unsigned long long)va,
                    (unsigned long long)size, strerror(errno));
    }
}
