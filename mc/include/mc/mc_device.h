/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Driver setup, context lifetime, device queries and the feature queries.  Every
 * other header needs a context from here (mc_init or mc_init_ex) first.
 */
#ifndef MC_DEVICE_H
#define MC_DEVICE_H

#include <mc/mc_types.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* sizeof(mc_init_params_t) as the caller compiled it, so the struct can
     * grow: a later libmc tells this layout from its own by the size.
     * mc_init_ex returns MC_EINVAL for a size it does not know (zero among
     * them); this one knows only its own. */
    size_t size;

    /* Bitmask of MC_FEAT_BIT(...) values to bring up.  Requesting a feature also
     * requests the ones it depends on, as libmc's feature table records: asking
     * for mc_experimental.h's MC_FEAT_XFER_SM brings MC_FEAT_COMPUTE_LAUNCH and
     * MC_FEAT_CE_DOORBELL_RING.  Features that are requested but unavailable on
     * this GPU are skipped, not an error -- query with mc_feature_supported()
     * afterwards.  Zero means MC_FEATURES_ALL. */
    uint64_t features;

    /* Which GPU to drive, as a CUDA ordinal (mc_device_get_count, honouring
     * CUDA_VISIBLE_DEVICES): 0 is the first.  mc_init_ex binds the whole context (RM
     * device/subdevice, UVM VA space, and every allocation) to that one GPU; MC_EINVAL for an
     * ordinal past the count. */
    int device;
} mc_init_params_t;

/* Whether `feature` is available on this context.  False either because the
 * GPU cannot do it, the build excluded it, or it was not requested at init. */
MC_API bool mc_feature_supported(const mc_ctx_t *ctx, mc_feature_t feature);

/* Human-readable feature name, for diagnostics.  Never NULL. */
MC_API const char *mc_feature_name(mc_feature_t feature);

/* Retain GPU ordinal 0's primary context: mc_device_primary_ctx_retain(out_ctx,
 * 0), as a libcuda program's first runtime call does.  mc_fini releases it.
 * Runs mc_driver_init if it has not run.  Returns MC_EVERSION, before any RM
 * object is allocated, when the loaded driver is not the release libmc was built
 * for.  On failure the details go to stderr and *out_ctx is NULL. */
MC_API mc_status_t mc_init(mc_ctx_t **out_ctx);

/* A new context of the caller's own, libcuda's cuCtxCreate: on the GPU ordinal
 * in `params`, with the features it asks for (NULL: ordinal 0, every feature),
 * never shared and never the primary context.  mc_fini destroys it.  The
 * research paths need one: the primary context brings up only what a libcuda
 * program has.
 *
 * Bringing up only what is asked for matters: the full set costs two extra VA
 * spaces, five extra channels and four kernel-module stagings, all of which a
 * caller doing plain host-authored copies never touches.
 *
 *   MC_EINVAL     — a null out_ctx or a negative ordinal; an ordinal at or past
 *                   the device count (from the implicit mc_driver_init).
 *   MC_EALLOC     — the context allocation or the VA pool reservation.
 *   MC_EARCH      — architecture detection.
 *   MC_EIOCTL     — anything else, including the first context's UVM VA-space
 *                   registration.
 *   MC_EVERSION   — as mc_init.
 *
 * *out_ctx is NULL on failure. */
MC_API mc_status_t mc_init_ex(mc_ctx_t **out_ctx, const mc_init_params_t *params);

/* Process-wide driver setup, libcuda's cuInit: one RM root client, one UVM fd,
 * and every GPU's objects, brought up in the order libcuda uses.  Call it first;
 * a second call makes no driver call and returns MC_OK.  mc_init runs it when
 * the caller has not.  Every probed GPU is attached; only the visible ones (see
 * mc_device_get_count) are registered with UVM.
 *
 *   MC_EINVAL     — `flags` is not zero; or CUDA_VISIBLE_DEVICES names a GPU
 *                   twice or leaves none (libcuda's 101 and 100).
 *   MC_EVERSION   — the loaded driver is not the release libmc was built for.
 *   MC_EIOCTL     — any other failure: an unopenable device node, a missing
 *                   CARD_INFO entry, more than 32 GPUs, a failed UVM open.
 *
 * A failed attempt tears down and can be retried.  Takes the process lock across
 * its driver calls, so any thread may call it. */
MC_API mc_status_t mc_driver_init(unsigned flags);

/* The number of visible GPUs, as cuDeviceGetCount.  MC_ENOTREADY before
 * mc_driver_init.  Ordinals run 0 to count-1 in CUDA order: PCI bus order,
 * filtered and permuted by CUDA_VISIBLE_DEVICES, read as libcuda reads it: the
 * first entry fixes the kind, PCI-order indices or "GPU-" and a unique,
 * case-insensitive hex prefix of the UUID (dashes ignored), and an entry of the
 * other kind, unparsable or out of range ends the list.
 * CUDA_DEVICE_ORDER=FASTEST_FIRST is taken as PCI order, which is untested on
 * identical GPUs.  Takes the process lock, so any thread may call it. */
MC_API mc_status_t mc_device_get_count(int *count);

/* The PCI address of GPU `ordinal` as "DDDD:BB:SS.F" (for example
 * "0000:5E:00.0"), written NUL-terminated into `buf` of `len` bytes.  Needs
 * room for 13 bytes; MC_EINVAL otherwise or for a bad ordinal.  Answered from
 * the table, with no driver call. */
MC_API mc_status_t mc_device_get_pci_bus_id(char *buf, int len, int ordinal);

/* The 16-byte UUID of GPU `ordinal` (the RM GPU UUID, as cuDeviceGetUuid).
 * Answered from the table, with no driver call. */
MC_API mc_status_t mc_device_get_uuid(unsigned char uuid[16], int ordinal);

/* The product name of GPU `ordinal` into `name` (NUL-terminated, truncated to
 * len).  Makes one driver call each time, as libcuda's cuDeviceGetName does.
 * MC_EIOCTL when that call fails. */
MC_API mc_status_t mc_device_get_name(char *name, int len, int ordinal);

/* The device memory of GPU `ordinal` in bytes.  Makes one driver call each
 * time, as libcuda's cuDeviceTotalMem does; the value is the one read at
 * mc_driver_init. */
MC_API mc_status_t mc_device_get_total_mem(size_t *bytes, int ordinal);

/* One device attribute of GPU `ordinal`, with `attr` a CU_DEVICE_ATTRIBUTE
 * number from cuda.h, and no driver call.  The sourced ones: 16
 * (MULTIPROCESSOR_COUNT), 33 (PCI_BUS_ID), 34 (PCI_DEVICE_ID), 50
 * (PCI_DOMAIN_ID), 75 and 76 (COMPUTE_CAPABILITY_MAJOR and _MINOR).  Any other
 * attribute is MC_EUNSUPPORTED for now. */
MC_API mc_status_t mc_device_get_attribute(int *value, int attr, int ordinal);

/* Release a context.  A primary context (mc_init, mc_device_primary_ctx_retain)
 * gives back one reference, as mc_device_primary_ctx_release; any other is
 * destroyed, as cuCtxDestroy.  Destroying frees the context's streams, events,
 * modules, allocations and channels, in strict LIFO order: a live allocation,
 * stream, event or module is freed, and its handle is invalid on return.  Frees
 * only the context's own
 * objects.  mc_driver_init's RM client, UVM fd and GPU objects live until the
 * process exits, and the last context of a GPU clears its clock boost and
 * unregisters its VA space.  MC_EINVAL for a NULL context, as cuCtxDestroy
 * (init/ctx_create).  The teardown is best-effort: a step that fails is
 * logged and the rest still run, and the call returns MC_OK. */
MC_API mc_status_t mc_fini(mc_ctx_t *ctx);

/* The calling thread's current-context stack, libcuda's cuCtxGetCurrent,
 * cuCtxSetCurrent, cuCtxPushCurrent and cuCtxPopCurrent.  Each thread has its own
 * stack.  mc_init_ex pushes the context it builds, as cuCtxCreate does; a primary
 * context is current only once pushed or set.  mc_ctx_get_current with no entry
 * answers NULL.  mc_ctx_set_current(NULL) pops the top (a no-op when empty), and
 * otherwise replaces it, or pushes onto an empty stack.  mc_ctx_pop_current on an
 * empty stack is MC_ECONTEXT; with a NULL out_ctx it still pops.  A NULL out_ctx to
 * mc_ctx_get_current and a NULL ctx to mc_ctx_push_current are MC_EINVAL.  From a host
 * function or callback, mc_ctx_get_current is MC_ENOT_PERMITTED, as libcuda's
 * (stream/host_func_call).  mc_fini pops its context when it tops the calling
 * thread's stack; elsewhere the entry stays, as libcuda's does.  The stack only names
 * contexts: libmc's other calls take theirs as an argument. */
MC_API mc_status_t mc_ctx_get_current(mc_ctx_t **out_ctx);
MC_API mc_status_t mc_ctx_set_current(mc_ctx_t *ctx);
MC_API mc_status_t mc_ctx_push_current(mc_ctx_t *ctx);
MC_API mc_status_t mc_ctx_pop_current(mc_ctx_t **out_ctx);

/* The primary contexts, libcuda's cuDevicePrimaryCtx*: one reference-counted
 * context per device, shared by every caller in the process, with what a
 * libcuda program has brought up (host copies, host registration, kernel
 * launch).  `dev` is a CUDA ordinal; one that names no device is MC_EDEVICE.
 * Each runs mc_driver_init if it has not run.
 *
 * mc_device_primary_ctx_retain builds the context at the first reference and
 * hands it out, the same pointer every time, at every later one.
 * mc_device_primary_ctx_release drops a reference and tears the context down
 * at the last; with none held it is MC_ECONTEXT.  mc_device_primary_ctx_reset
 * tears the context down now and keeps the count: the handle stays valid, work
 * through it is MC_ECONTEXT_DESTROYED, and the next retain rebuilds it and
 * returns the same handle, as libcuda (libcuda-research init/primary_reset).
 * Only the context handle survives: a teardown frees what mc_fini of a
 * context frees, so the context's streams, events, modules, pools and
 * allocations die with it, and their handles stay invalid after the next
 * retain.  A reset or the last release must not race other calls on that
 * context; libcuda's behaviour there is not measured.
 *
 * mc_device_primary_ctx_get_state reports the flags and whether the context is
 * built; mc_device_primary_ctx_set_flags sets the flags, which libmc keeps and
 * reports but does not act on.  Neither reaches the driver. */
MC_API mc_status_t mc_device_primary_ctx_retain(mc_ctx_t **out_ctx, int dev);
MC_API mc_status_t mc_device_primary_ctx_release(int dev);
MC_API mc_status_t mc_device_primary_ctx_reset(int dev);
MC_API mc_status_t mc_device_primary_ctx_get_state(int dev, unsigned *flags, int *active);
MC_API mc_status_t mc_device_primary_ctx_set_flags(int dev, unsigned flags);

/* The GPU's SM version as nvcc spells it: 86 for sm_86, stored in
 * *out_sm_version.  MC_EINVAL for a NULL context or out parameter, with
 * *out_sm_version zero. */
MC_API mc_status_t mc_sm_version(const mc_ctx_t *ctx, int *out_sm_version);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_DEVICE_H */
