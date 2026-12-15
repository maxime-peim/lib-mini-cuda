/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/ptr_index.c — the process's pointer index, after jemalloc's rtree
 * (include/jemalloc/internal/rtree.h): a radix tree over the address, read
 * with atomic loads and no lock, whose nodes are never freed.
 *
 * Three levels of 512 slots take VA bits 47..21, so a leaf word stands for one
 * 2 MiB granule.  It holds either the record of the one allocation covering
 * the whole granule (tag bit set) or a granule table: a record pointer for
 * each 512-byte unit, the size every piece is cut in (block pieces,
 * pool units).  Every unit and granule an allocation covers names its record,
 * as jemalloc registers every page of an extent, so an interior pointer
 * resolves in one walk.
 *
 * Writers take `write_lock`.  A record is filled before a release store
 * publishes it, and readers load with acquire.  Records are never freed, only
 * reused, so a lookup racing a free reads a stale record, never freed memory.
 * A record's fields sit behind a sequence count, odd while a writer changes
 * them: a reader that saw it change looks again.
 */

#include "memory/ptr_index.h"

#include "base/log.h"
#include "context/context.h"
#include "memory/pointer.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LEVEL_BITS 9
#define LEVEL_SLOTS (1u << LEVEL_BITS)
#define GRANULE_SHIFT 21 /* 2 MiB */
#define UNIT_SHIFT 9     /* 512 B */
#define GRANULE_UNITS (1u << (GRANULE_SHIFT - UNIT_SHIFT))
#define VA_BITS 48
#define WHOLE 1u /* tag: the leaf word is a record covering the granule */

#define ENTRY_WORDS ((sizeof(mc_ptr_entry_t) + 7) / 8)

typedef struct record {
    _Atomic(unsigned) seq;
    _Atomic(uint64_t) word[ENTRY_WORDS]; /* an mc_ptr_entry_t, word by word */
    /* Writers only. */
    NvU64 base;
    NvU64 size;
    const mc_ctx_t *owner; /* nullptr while free */
    struct record *next_free;
} record_t;

typedef struct {
    _Atomic(record_t *) unit[GRANULE_UNITS];
} granule_t;

typedef struct {
    _Atomic(uintptr_t) word[LEVEL_SLOTS]; /* a record | WHOLE, a granule_t, or 0 */
    granule_t *table[LEVEL_SLOTS];        /* writers only: each slot's table, kept */
} leaf_t;

typedef struct {
    _Atomic(void *) child[LEVEL_SLOTS];
} node_t;

static node_t g_root;
static pthread_mutex_t write_lock = PTHREAD_MUTEX_INITIALIZER;
static record_t *free_records;

/* The records handed out, for mc__ptr_index_drop: chunks never freed. */
#define CHUNK_RECORDS 256

typedef struct chunk {
    record_t r[CHUNK_RECORDS];
    struct chunk *next;
} chunk_t;

static chunk_t *chunks;

static unsigned level(NvU64 va, int i) {
    return (unsigned)(va >> (GRANULE_SHIFT + LEVEL_BITS * (2 - i))) & (LEVEL_SLOTS - 1);
}

/* The leaf for `va`, made on the way when `make`; nullptr when absent or out of
 * memory.  Writers only when `make`. */
static leaf_t *leaf_of(NvU64 va, bool make) {
    node_t *n = &g_root;

    for (int i = 0; i < 2; i++) {
        _Atomic(void *) *slot = &n->child[level(va, i)];
        void *c = atomic_load_explicit(slot, memory_order_acquire);

        if (c == nullptr) {
            if (!make) {
                return nullptr;
            }

            c = calloc(1, i == 0 ? sizeof(node_t) : sizeof(leaf_t));
            if (c == nullptr) {
                return nullptr;
            }

            atomic_store_explicit(slot, c, memory_order_release);
        }

        n = c;
    }

    return (leaf_t *)n;
}

static record_t *take_record(void) {
    record_t *r = free_records;

    if (r == nullptr) {
        chunk_t *c = calloc(1, sizeof(*c));

        if (c == nullptr) {
            return nullptr;
        }

        c->next = chunks;
        chunks = c;
        for (int i = CHUNK_RECORDS - 1; i >= 0; i--) {
            c->r[i].next_free = free_records;
            free_records = &c->r[i];
        }

        r = free_records;
    }

    free_records = r->next_free;
    return r;
}

/* Point every granule and unit of [base, base+size) at `r`, or, when `r` is
 * nullptr, clear those that still name `gone`: a later allocation at the same
 * address keeps its own.  False when a node or table cannot be made. */
static bool cover(NvU64 base, NvU64 size, record_t *r, record_t *gone) {
    NvU64 end = base + size;

    for (NvU64 g = base >> GRANULE_SHIFT; g <= (end - 1) >> GRANULE_SHIFT; g++) {
        NvU64 g_lo = g << GRANULE_SHIFT;
        NvU64 g_hi = g_lo + (1ULL << GRANULE_SHIFT);
        leaf_t *lf = leaf_of(g_lo, r != nullptr);
        unsigned i = level(g_lo, 2);
        granule_t *t;

        if (lf == nullptr) {
            if (r == nullptr) {
                continue;
            }

            return false;
        }

        if (base <= g_lo && end >= g_hi) {
            uintptr_t was = (uintptr_t)gone | WHOLE;

            if (r != nullptr) {
                atomic_store_explicit(&lf->word[i], (uintptr_t)r | WHOLE, memory_order_release);
            } else {
                atomic_compare_exchange_strong_explicit(&lf->word[i], &was, 0, memory_order_release,
                                                        memory_order_relaxed);
            }

            continue;
        }

        t = lf->table[i];
        if (t == nullptr) {
            if (r == nullptr) {
                continue;
            }

            t = lf->table[i] = calloc(1, sizeof(*t));
            if (t == nullptr) {
                return false;
            }
        }

        for (NvU64 u = (base > g_lo ? base : g_lo) >> UNIT_SHIFT;
             u <= ((end < g_hi ? end : g_hi) - 1) >> UNIT_SHIFT; u++) {
            record_t *was = gone;

            if (r != nullptr) {
                atomic_store_explicit(&t->unit[u & (GRANULE_UNITS - 1)], r, memory_order_release);
            } else {
                atomic_compare_exchange_strong_explicit(&t->unit[u & (GRANULE_UNITS - 1)], &was,
                                                        nullptr, memory_order_release,
                                                        memory_order_relaxed);
            }
        }

        if (r != nullptr) {
            atomic_store_explicit(&lf->word[i], (uintptr_t)t, memory_order_release);
        }
    }

    return true;
}

/* Set `r`'s entry, readers seeing either the old one or the new: each word is
 * stored with release, so the odd count is seen before it. */
static void record_set(record_t *r, const mc_ptr_entry_t *e) {
    uint64_t w[ENTRY_WORDS] = {};
    unsigned s = atomic_load_explicit(&r->seq, memory_order_relaxed);

    memcpy(w, e, sizeof(*e));
    r->base = e->base;
    r->size = e->size;
    r->owner = e->ctx;
    atomic_store_explicit(&r->seq, s + 1, memory_order_relaxed);
    for (size_t i = 0; i < ENTRY_WORDS; i++) {
        atomic_store_explicit(&r->word[i], w[i], memory_order_release);
    }

    atomic_store_explicit(&r->seq, s + 2, memory_order_release);
}

/* `r`'s entry as of one moment; false while a writer changes it.  Each word is
 * loaded with acquire, so the count is read again after them. */
static bool record_get(record_t *r, mc_ptr_entry_t *e) {
    uint64_t w[ENTRY_WORDS];
    unsigned s = atomic_load_explicit(&r->seq, memory_order_acquire);

    for (size_t i = 0; i < ENTRY_WORDS; i++) {
        w[i] = atomic_load_explicit(&r->word[i], memory_order_acquire);
    }

    memcpy(e, w, sizeof(*e));
    return (s & 1) == 0 && atomic_load_explicit(&r->seq, memory_order_relaxed) == s;
}

static void release(record_t *r) {
    cover(r->base, r->size, nullptr, r);
    record_set(r, &(mc_ptr_entry_t){});
    r->next_free = free_records;
    free_records = r;
}

static record_t *record_at(NvU64 p) {
    leaf_t *lf = leaf_of(p, false);
    uintptr_t w;
    granule_t *t;

    if (lf == nullptr) {
        return nullptr;
    }

    w = atomic_load_explicit(&lf->word[level(p, 2)], memory_order_acquire);
    if (w & WHOLE) {
        return (record_t *)(w & ~(uintptr_t)WHOLE);
    }

    t = (granule_t *)w;
    return t == nullptr ? nullptr
                        : atomic_load_explicit(&t->unit[(p >> UNIT_SHIFT) & (GRANULE_UNITS - 1)],
                                               memory_order_acquire);
}

static mc_ptr_entry_t entry_of(mc_ctx_t *ctx, const mc_alloc_t *slot) {
    mc_ptr_entry_t e = {.base = (NvU64)(uintptr_t)slot->ptr,
                        .size = slot->size,
                        .gpu_va = slot->gpu_va,
                        .ctx = ctx,
                        .slot = (int)(slot - ctx->allocs)};

    mc__pointer_snapshot(ctx, slot, &e.snap);
    return e;
}

/* The record of the allocation `ctx` holds at `b`, or nullptr.  Writers. */
static record_t *owned(const mc_ctx_t *ctx, NvU64 b) {
    record_t *r = b < 1ULL << VA_BITS ? record_at(b) : nullptr;

    return r != nullptr && r->owner != nullptr && (ctx == nullptr || r->owner == ctx) &&
                   r->base == b
               ? r
               : nullptr;
}

void mc__ptr_index_add(mc_ctx_t *ctx, const mc_alloc_t *slot) {
    NvU64 base = (NvU64)(uintptr_t)slot->ptr;
    record_t *r;

    if (slot->ptr == nullptr || slot->size == 0 || base + slot->size > 1ULL << VA_BITS) {
        return;
    }

    pthread_mutex_lock(&write_lock);
    r = take_record();
    if (r != nullptr) {
        mc_ptr_entry_t e = entry_of(ctx, slot);

        record_set(r, &e);
        if (!cover(base, slot->size, r, nullptr)) {
            release(r);
            r = nullptr;
        }
    }

    pthread_mutex_unlock(&write_lock);
    if (r == nullptr) {
        MC_WARN_LOG("pointer index: no room for %p; other contexts will not find it", slot->ptr);
    }
}

void mc__ptr_index_update(mc_ctx_t *ctx, const mc_alloc_t *slot) {
    record_t *r;

    pthread_mutex_lock(&write_lock);
    r = owned(ctx, (NvU64)(uintptr_t)slot->ptr);
    if (r != nullptr) {
        mc_ptr_entry_t e = entry_of(ctx, slot);

        record_set(r, &e);
    }

    pthread_mutex_unlock(&write_lock);
}

void mc__ptr_index_remove(const void *base) {
    record_t *r;

    pthread_mutex_lock(&write_lock);
    r = owned(nullptr, (NvU64)(uintptr_t)base);
    if (r != nullptr) {
        release(r);
    }

    pthread_mutex_unlock(&write_lock);
}

void mc__ptr_index_drop(const mc_ctx_t *ctx) {
    pthread_mutex_lock(&write_lock);
    for (chunk_t *c = chunks; c != nullptr; c = c->next) {
        for (int i = 0; i < CHUNK_RECORDS; i++) {
            if (c->r[i].owner == ctx) {
                release(&c->r[i]);
            }
        }
    }

    pthread_mutex_unlock(&write_lock);
}

bool mc__ptr_index_find(const void *ptr, mc_ptr_entry_t *out, NvU64 *out_offset) {
    NvU64 p = (NvU64)(uintptr_t)ptr;
    record_t *r;

    if (p >= 1ULL << VA_BITS) {
        return false;
    }

    do {
        r = record_at(p);
        if (r == nullptr) {
            return false;
        }
    } while (!record_get(r, out));

    if (out->ctx == nullptr || p < out->base || p - out->base >= out->size) {
        return false;
    }

    *out_offset = p - out->base;
    return true;
}

mc_ctx_t *mc__ptr_index_owner(const void *ptr) {
    mc_ptr_entry_t e;
    NvU64 off;

    /* The index keeps owners const for its readers; a caller with no context acts through it. */
    return mc__ptr_index_find(ptr, &e, &off) ? (mc_ctx_t *)e.ctx : nullptr;
}
