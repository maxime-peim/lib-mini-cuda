/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * memory/advise.c — mc_mem_advise and mc_mem_range_get_attribute(s): advice on
 * managed memory, as cuMemAdvise gives it, and the range queries that read it
 * back.
 *
 * libcuda, measured on an A2 (615.71.09, probes/memory/mem_advise in
 * libcuda-research):
 *   - each advice is one UVM call over the host pages the range touches,
 *     repeated or not: ENABLE/DISABLE_READ_DUPLICATION, SET_PREFERRED_LOCATION
 *     (the GPU's UUID with NUMA node 0, or the CPU's with -1),
 *     UNSET_PREFERRED_LOCATION, SET/UNSET_ACCESSED_BY (the GPU's or the
 *     CPU's UUID);
 *   - a host NUMA location makes no call: read-mostly and the preferred
 *     location accept it and do nothing, accessed-by refuses it;
 *   - range queries make no call: libcuda answers from the advice it
 *     recorded, per page, so a piece sharing a page with an advised one
 *     reads as advised.
 */
#include "memory/advise.h"

#include "base/page.h"
#include "context/context.h"
#include "driver/uvm.h"
#include "memory/alloc.h"
#include "memory/block.h"

#include <mc/mc.h>

#include <nvCpuUuid.h>
#include <nvstatus.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

/* The advice bits of a page (mc_page_hint_t.advice).  The two preferred bits
 * are never both set. */
enum {
    ADVICE_READ_MOSTLY = 1u << 0,
    ADVICE_PREFERRED_GPU = 1u << 1,
    ADVICE_PREFERRED_CPU = 1u << 2,
    ADVICE_ACCESSED_GPU = 1u << 3,
    ADVICE_ACCESSED_CPU = 1u << 4,
};

#define ADVICE_PREFERRED (ADVICE_PREFERRED_GPU | ADVICE_PREFERRED_CPU)

/* CUDA's CU_DEVICE_CPU and CU_DEVICE_INVALID. */
#define LOCATION_HOST (-1)
#define LOCATION_NONE (-2)

mc_status_t mc__managed_pages(mc_ctx_t *ctx, const void *ptr, size_t n, mc_managed_pages_t *out) {
    NvU64 page = mc__page_bytes();
    NvU64 p = (NvU64)(uintptr_t)ptr;
    NvU64 off = 0;
    const mc_alloc_t *slot;

    if (n == 0 || p + n < p) {
        return MC_EINVAL;
    }

    slot = mc__alloc_table_find(ctx, ptr, &off);
    out->block = nullptr;
    if (slot != nullptr && off < slot->requested) {
        if (slot->kind != MC_ALLOC_MANAGED || n > slot->requested - off) {
            return MC_EINVAL;
        }

        out->block = mc__block_at(ctx, slot->block);
    }

    out->base = mc__align_down(p, page);
    out->length = mc__align_up(p + n, page) - out->base;
    return MC_OK;
}

/* The hints of the pages `pg` covers, or nullptr for memory libmc does not
 * know. */
static mc_page_hint_t *hints_of(const mc_managed_pages_t *pg) {
    if (pg->block == nullptr) {
        return nullptr;
    }

    return pg->block->hints + (pg->base - pg->block->va) / mc__page_bytes();
}

/* Clear the advice bits `clear`, then set the bits `set`, on every page of
 * `pg`. */
static void record(const mc_managed_pages_t *pg, uint8_t clear, uint8_t set) {
    mc_page_hint_t *h = hints_of(pg);

    for (NvU64 i = 0; h != nullptr && i < pg->length / mc__page_bytes(); i++) {
        h[i].advice = (uint8_t)((h[i].advice & ~clear) | set);
    }
}

void mc__managed_record_prefetch(const mc_managed_pages_t *pg, mc_mem_location_t location) {
    mc_page_hint_t *h = hints_of(pg);
    /* libcuda reads the host's id back as -1, a NUMA node's as given. */
    int32_t id = location.type == MC_MEM_LOCATION_TYPE_HOST ? LOCATION_HOST : location.id;

    for (NvU64 i = 0; h != nullptr && i < pg->length / mc__page_bytes(); i++) {
        h[i].prefetch_type = (uint8_t)location.type;
        h[i].prefetch_id = id;
    }
}

static mc_status_t status_of(NV_STATUS st) {
    if (st == NV_OK) {
        return MC_OK;
    }

    return st == NV_ERR_INVALID_ADDRESS ? MC_EINVAL : MC_EIOCTL;
}

/* One UVM call for `advice` over `pg`, with the location already checked. */
static NV_STATUS advise_uvm(mc_ctx_t *ctx, const mc_managed_pages_t *pg, mc_mem_advise_t advice,
                            bool host) {
    const NvU8 *uuid = host ? NV_PROCESSOR_UUID_CPU_DEFAULT.uuid : ctx->gpu_inst_uuid;
    int fd = ctx->uvm_fd;

    switch (advice) {
    case MC_MEM_ADVISE_SET_READ_MOSTLY:
        return mc__uvm_enable_read_duplication(fd, pg->base, pg->length);
    case MC_MEM_ADVISE_UNSET_READ_MOSTLY:
        return mc__uvm_disable_read_duplication(fd, pg->base, pg->length);
    case MC_MEM_ADVISE_SET_PREFERRED_LOCATION:
        return mc__uvm_set_preferred_location(fd, pg->base, pg->length, uuid, host ? -1 : 0);
    case MC_MEM_ADVISE_UNSET_PREFERRED_LOCATION:
        return mc__uvm_unset_preferred_location(fd, pg->base, pg->length);
    case MC_MEM_ADVISE_SET_ACCESSED_BY:
        return mc__uvm_set_accessed_by(fd, pg->base, pg->length, uuid);
    case MC_MEM_ADVISE_UNSET_ACCESSED_BY:
        return mc__uvm_unset_accessed_by(fd, pg->base, pg->length, uuid);
    }

    return NV_ERR_INVALID_ARGUMENT;
}

mc_status_t mc_mem_advise(mc_ctx_t *ctx, const void *ptr, size_t n, mc_mem_advise_t advice,
                          mc_mem_location_t location) {
    MC_CTX_REQUIRED(ctx);
    bool numa = location.type == MC_MEM_LOCATION_TYPE_HOST_NUMA ||
                location.type == MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT;
    bool host = location.type == MC_MEM_LOCATION_TYPE_HOST;
    bool accessed =
        advice == MC_MEM_ADVISE_SET_ACCESSED_BY || advice == MC_MEM_ADVISE_UNSET_ACCESSED_BY;
    uint8_t accessed_bit = host ? ADVICE_ACCESSED_CPU : ADVICE_ACCESSED_GPU;
    bool gpu;
    mc_managed_pages_t pg;
    mc_status_t st;

    if (advice < MC_MEM_ADVISE_SET_READ_MOSTLY || advice > MC_MEM_ADVISE_UNSET_ACCESSED_BY ||
        location.type < MC_MEM_LOCATION_TYPE_DEVICE ||
        location.type > MC_MEM_LOCATION_TYPE_HOST_NUMA_CURRENT) {
        return MC_EINVAL;
    }

    gpu = location.type == MC_MEM_LOCATION_TYPE_DEVICE && location.id == ctx->device_index;
    st = mc__managed_pages(ctx, ptr, n, &pg);
    if (st != MC_OK) {
        return st;
    }

    /* Which location each advice takes, as libcuda takes it. */
    if (numa) {
        return accessed ? MC_EINVAL : MC_OK;
    }

    if (!host && !gpu && (accessed || advice == MC_MEM_ADVISE_SET_PREFERRED_LOCATION)) {
        return MC_EINVAL;
    }

    st = status_of(advise_uvm(ctx, &pg, advice, host));
    if (st != MC_OK) {
        return st;
    }

    switch (advice) {
    case MC_MEM_ADVISE_SET_READ_MOSTLY:
        record(&pg, 0, ADVICE_READ_MOSTLY);
        break;
    case MC_MEM_ADVISE_UNSET_READ_MOSTLY:
        record(&pg, ADVICE_READ_MOSTLY, 0);
        break;
    case MC_MEM_ADVISE_SET_PREFERRED_LOCATION:
        record(&pg, ADVICE_PREFERRED, host ? ADVICE_PREFERRED_CPU : ADVICE_PREFERRED_GPU);
        break;
    case MC_MEM_ADVISE_UNSET_PREFERRED_LOCATION:
        record(&pg, ADVICE_PREFERRED, 0);
        break;
    case MC_MEM_ADVISE_SET_ACCESSED_BY:
        record(&pg, 0, accessed_bit);
        break;
    case MC_MEM_ADVISE_UNSET_ACCESSED_BY:
        record(&pg, accessed_bit, 0);
        break;
    }

    return MC_OK;
}

/* What every page of `pg` has: the advice bits all share, and the last
 * prefetch if all share it; nothing for memory libmc does not know. */
static mc_page_hint_t common_hints(const mc_managed_pages_t *pg) {
    const mc_page_hint_t *h = hints_of(pg);
    mc_page_hint_t all = {};

    if (h == nullptr) {
        return all;
    }

    all = h[0];
    for (NvU64 i = 1; i < pg->length / mc__page_bytes(); i++) {
        all.advice &= h[i].advice;
        if (h[i].prefetch_type != all.prefetch_type || h[i].prefetch_id != all.prefetch_id) {
            all.prefetch_type = MC_MEM_LOCATION_TYPE_INVALID;
        }
    }

    return all;
}

static void put_int(void *out, int v) {
    memcpy(out, &v, sizeof(v));
}

/* Write `attr` of `h` to `data`, of `size` bytes. */
static mc_status_t put(const mc_ctx_t *ctx, const mc_page_hint_t *h, mc_mem_range_attr_t attr,
                       void *data, size_t size) {
    uint8_t advice = h->advice;
    int preferred = LOCATION_NONE;
    int type = MC_MEM_LOCATION_TYPE_INVALID;
    int prefetched = LOCATION_NONE;
    int prefetched_id = LOCATION_NONE;

    if (data == nullptr) {
        return MC_EINVAL;
    }

    if (attr == MC_MEM_RANGE_ATTR_ACCESSED_BY) {
        size_t count = size / sizeof(int);
        size_t i = 0;

        if (count == 0 || size % sizeof(int) != 0) {
            return MC_EINVAL;
        }

        if ((advice & ADVICE_ACCESSED_GPU) != 0) {
            put_int((int *)data + i++, ctx->device_index);
        }

        if ((advice & ADVICE_ACCESSED_CPU) != 0 && i < count) {
            put_int((int *)data + i++, LOCATION_HOST);
        }

        while (i < count) {
            put_int((int *)data + i++, LOCATION_NONE);
        }

        return MC_OK;
    }

    if (size != sizeof(int)) {
        return MC_EINVAL;
    }

    if (h->prefetch_type == MC_MEM_LOCATION_TYPE_DEVICE) {
        prefetched = prefetched_id = h->prefetch_id;
    } else if (h->prefetch_type != MC_MEM_LOCATION_TYPE_INVALID) {
        prefetched = LOCATION_HOST;
        prefetched_id = h->prefetch_id;
    }

    if ((advice & ADVICE_PREFERRED_GPU) != 0) {
        preferred = ctx->device_index;
        type = MC_MEM_LOCATION_TYPE_DEVICE;
    } else if ((advice & ADVICE_PREFERRED_CPU) != 0) {
        preferred = LOCATION_HOST;
        type = MC_MEM_LOCATION_TYPE_HOST;
    }

    switch (attr) {
    case MC_MEM_RANGE_ATTR_READ_MOSTLY:
        put_int(data, (advice & ADVICE_READ_MOSTLY) != 0);
        return MC_OK;
    case MC_MEM_RANGE_ATTR_PREFERRED_LOCATION:
    case MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_ID:
        put_int(data, preferred);
        return MC_OK;
    case MC_MEM_RANGE_ATTR_PREFERRED_LOCATION_TYPE:
        put_int(data, type);
        return MC_OK;
    case MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION:
        put_int(data, prefetched);
        return MC_OK;
    case MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_ID:
        put_int(data, prefetched_id);
        return MC_OK;
    case MC_MEM_RANGE_ATTR_LAST_PREFETCH_LOCATION_TYPE:
        put_int(data, h->prefetch_type);
        return MC_OK;
    case MC_MEM_RANGE_ATTR_ACCESSED_BY:
        break;
    }

    return MC_EINVAL;
}

mc_status_t mc_mem_range_get_attribute(mc_ctx_t *ctx, void *data, size_t data_size,
                                       mc_mem_range_attr_t attr, const void *ptr, size_t n) {
    MC_CTX_REQUIRED(ctx);
    return mc_mem_range_get_attributes(ctx, &data, &data_size, &attr, 1, ptr, n);
}

mc_status_t mc_mem_range_get_attributes(mc_ctx_t *ctx, void **data, const size_t *data_sizes,
                                        const mc_mem_range_attr_t *attrs, size_t count,
                                        const void *ptr, size_t n) {
    MC_CTX_REQUIRED(ctx);
    mc_page_hint_t hints;
    mc_managed_pages_t pg;
    mc_status_t st;

    if (data == nullptr || data_sizes == nullptr || attrs == nullptr || count == 0) {
        return MC_EINVAL;
    }

    st = mc__managed_pages(ctx, ptr, n, &pg);
    if (st != MC_OK) {
        return st;
    }

    hints = common_hints(&pg);
    for (size_t i = 0; i < count; i++) {
        st = put(ctx, &hints, attrs[i], data[i], data_sizes[i]);
        if (st != MC_OK) {
            return st;
        }
    }

    return MC_OK;
}
