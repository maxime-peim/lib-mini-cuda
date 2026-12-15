/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * mc_memcpy_sm_test — the research copies decline before they submit.
 * mc_memcpy_sm: a pointer outside every carrier allocation, including one
 * from mc_malloc_*, is MC_EINVAL, and a carrier pair on a context without
 * MC_FEAT_XFER_SM (every non-Hopper GPU, and any context brought up with
 * MC_FEATURES_BASIC) is MC_EUNSUPPORTED.  mc_carrier_*: a pair across two
 * carriers is MC_EINVAL, a carrier the context never brought up is
 * MC_EUNSUPPORTED with the out pointer null, and the UVM VA space is not a
 * carrier.  No GPU: the tables are filled directly.  Without the research
 * paths the functions do not exist and there is nothing to test.
 */

#include "context/context.h"
#include "gpu/process.h"
#include "memory/alloc.h"

#include <mc/mc.h>

#include <stdio.h>
#include <stdlib.h>

#if MC_ENABLE_EXPERIMENTAL
#include "experimental/ext.h"

#include <mc/mc_experimental.h>

static int failures;

#define EXPECT(cond)                                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                 \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define CARRIER_D 0x20000000000ULL
#define CARRIER_H 0x20000200000ULL
#define FB_D 0x30000000000ULL
#define UVM_D 0x10008000000ULL
#define UVM_H 0x10008200000ULL
#define SIZE 4096u

static void add_uvm(mc_ctx_t *ctx, NvU64 va) {
    mc_alloc_t *s = mc__alloc_table_insert(ctx);
    *s = (mc_alloc_t){.ptr = (void *)va, .gpu_va = va, .size = SIZE, .requested = SIZE};
}

static void add_carrier(mc_ctx_t *ctx, NvU64 va, mc_vas_t vas) {
    struct mc_ext *ext = ctx->ext;

    ext->carriers[ext->carrier_len++] =
        (struct mc_carrier_alloc){.ptr = (void *)va, .gpu_va = va, .size = SIZE, .vas = vas};
}

int main(void) {
    mc_ctx_t *ctx = calloc(1, sizeof(*ctx));
    void *p = (void *)CARRIER_D;
    uint64_t va = 0;

    mc__process_ready(); /* the contexts below are built by hand */

    ctx->ext = calloc(1, sizeof(*ctx->ext));
    ctx->ext->carriers = calloc(4, sizeof(*ctx->ext->carriers));
    ctx->ext->carrier_cap = 4;
    add_carrier(ctx, CARRIER_D, MC_VAS_SYSMEM_CARRIER);
    add_carrier(ctx, CARRIER_H, MC_VAS_SYSMEM_CARRIER);
    add_carrier(ctx, FB_D, MC_VAS_FB_CARRIER);
    add_uvm(ctx, UVM_D);
    add_uvm(ctx, UVM_H);

    EXPECT(!mc_feature_supported(ctx, MC_FEAT_XFER_SM));
    EXPECT(mc_memcpy_sm(ctx, (void *)CARRIER_H, (void *)CARRIER_D, SIZE) == MC_EUNSUPPORTED);
    EXPECT(mc_memcpy_sm(ctx, (void *)UVM_H, (void *)UVM_D, SIZE) == MC_EINVAL);
    EXPECT(mc_memcpy_sm(ctx, (void *)0x1234, (void *)CARRIER_D, SIZE) == MC_EINVAL);
    EXPECT(mc_memcpy_sm(ctx, (void *)CARRIER_H, (void *)CARRIER_D, SIZE + 1) == MC_EINVAL);
    EXPECT(mc_memcpy_sm(nullptr, (void *)CARRIER_H, (void *)CARRIER_D, SIZE) == MC_EINVAL);

    EXPECT(mc_carrier_memcpy(ctx, (void *)FB_D, (void *)CARRIER_H, SIZE) == MC_EINVAL);
    EXPECT(mc_carrier_memcpy(ctx, (void *)CARRIER_D, (void *)UVM_H, SIZE) == MC_EINVAL);
    EXPECT(mc_carrier_memcpy(ctx, (void *)CARRIER_D, (void *)CARRIER_H, SIZE) == MC_EUNSUPPORTED);
    EXPECT(mc_carrier_gpu_va(ctx, (char *)CARRIER_H + 16, &va) == MC_OK && va == CARRIER_H + 16);
    EXPECT(mc_carrier_gpu_va(ctx, (void *)UVM_H, &va) == MC_EINVAL && va == 0);
    EXPECT(mc_carrier_free(ctx, (char *)CARRIER_H + 16) == MC_EINVAL);
    EXPECT(mc_carrier_malloc_device(ctx, MC_VAS_FB_CARRIER, SIZE, &p) == MC_EUNSUPPORTED &&
           p == nullptr);
    p = (void *)CARRIER_D;
    EXPECT(mc_carrier_malloc_host(ctx, MC_VAS_UVM, SIZE, &p) == MC_EINVAL && p == nullptr);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }

    printf("PASS: the research copies decline before submitting\n");
    return 0;
}
#else
int main(void) {
    printf("PASS: mc_memcpy_sm is not built without the research paths\n");
    return 0;
}
#endif
