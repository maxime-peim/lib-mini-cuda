/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * Types and constants every public header uses: the MC_API export marker, the
 * opaque handles, the status codes and the optional features.  mc.h includes this first; the others
 * include it.
 */
#ifndef MC_TYPES_H
#define MC_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Export marker for the public ABI.  The library is compiled with
 * -fvisibility=hidden, so every symbol is library-private unless it carries
 * MC_API.  A version script (mc/libmc.map) enforces the same set at link
 * time; the two must agree.  Consumers compiling against this header get a
 * plain declaration.
 *
 * Everything the library's private headers declare is deliberately NOT exported: those
 * are the library's cross-file helpers, with a double underscore after mc to
 * say so (STYLE.md). */
#if defined(MC_BUILDING_LIBMC) && defined(__GNUC__)
#define MC_API __attribute__((visibility("default")))
#else
#define MC_API
#endif

typedef struct mc_ctx mc_ctx_t;
typedef struct mc_stream mc_stream_t;
typedef struct mc_event mc_event_t;

/* A status must be looked at: under C23 a call whose mc_status_t is dropped
 * is a compiler warning.  Cast the call to (void) to drop one on purpose. */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#define MC_NODISCARD [[nodiscard]]
#else
#define MC_NODISCARD
#endif

/* The numbers of the statuses with a CUDA counterpart equal CUresult's
 * (cuda.h), so a caller can compare them with a CUDA error directly.  The
 * libmc-only statuses sit above CUDA_ERROR_UNKNOWN (999), the largest
 * CUresult value, and have no CUresult counterpart. */
typedef enum MC_NODISCARD {
    MC_OK = 0,     /* CUDA_SUCCESS */
    MC_EINVAL = 1, /* CUDA_ERROR_INVALID_VALUE: bad argument (size == 0, unknown pointer, ...) */
    MC_EALLOC = 2, /* CUDA_ERROR_OUT_OF_MEMORY: allocation table full / OOM / vidmem refused */
    /* a call before mc_driver_init, checked before the arguments, as libcuda
     * before cuInit (libcuda-research memory/mem_states) */
    MC_ENOT_INITIALIZED = 3, /* CUDA_ERROR_NOT_INITIALIZED */
    /* a call once the process has begun to exit: mc_driver_init registers an
     * atexit handler that marks it, as libcuda's teardown does, and no
     * driver call follows (memory/mem_states).  Nothing is released. */
    MC_EDEINITIALIZED = 4, /* CUDA_ERROR_DEINITIALIZED */
    /* a device ordinal that names no device */
    MC_EDEVICE = 101, /* CUDA_ERROR_INVALID_DEVICE */
    /* a query that needs a context made with none, such as a device pointer */
    MC_ECONTEXT = 201, /* CUDA_ERROR_INVALID_CONTEXT */
    /* a handle that names no object, such as a NULL event */
    MC_EHANDLE = 400, /* CUDA_ERROR_INVALID_HANDLE */
    /* a pointer imported again while its import stands, with a size of 0 */
    MC_EILLEGAL_STATE = 401, /* CUDA_ERROR_ILLEGAL_STATE */
    /* a pointer that no allocation holds */
    MC_ENOTFOUND = 500, /* CUDA_ERROR_NOT_FOUND */
    /* The GPU reported an error on the channel the work ran on, and RM tore
     * the channel down: that work will never finish, and the stream that owns
     * the channel is unusable.  Work that waits on it, on that stream or
     * through an event, reports the same status.  Unlike libcuda's, the error
     * goes no further: the context and its other streams carry on (README).
     * Which status follows from RM's error code, as libcuda's
     * (libcuda-research module/fault): */
    MC_EILLEGAL_ADDRESS = 700, /* CUDA_ERROR_ILLEGAL_ADDRESS: an MMU fault */
    MC_ELAUNCH_FAILED = 719,   /* CUDA_ERROR_LAUNCH_FAILED: any other error */
    /* mc_host_register of a range that is already registered, and
     * mc_host_unregister of a pointer that never was (memory/mem_claims_host) */
    MC_EHOST_MEMORY_ALREADY_REGISTERED = 712, /* CUDA_ERROR_HOST_MEMORY_ALREADY_REGISTERED */
    MC_EHOST_MEMORY_NOT_REGISTERED = 713,     /* CUDA_ERROR_HOST_MEMORY_NOT_REGISTERED */
    /* work through a primary context mc_device_primary_ctx_reset tore down;
     * the next retain rebuilds it (libcuda-research init/primary_reset) */
    MC_ECONTEXT_DESTROYED = 709, /* CUDA_ERROR_CONTEXT_IS_DESTROYED */
    /* a call libcuda refuses from inside a host function or callback: context
     * allocation, and a synchronize of the stream the function runs in, which
     * would wait for the function itself (stream/hostfn.c) */
    MC_ENOT_PERMITTED = 800, /* CUDA_ERROR_NOT_PERMITTED */
    /* mc_stream_query / mc_event_query: the work is still in
     * flight.  Not an error. */
    MC_ENOTREADY = 600, /* CUDA_ERROR_NOT_READY */
    /* the operation needs a feature this GPU or this
     * build does not provide.  Distinct from MC_EINVAL:
     * the arguments are fine, the capability is absent.
     * Query with mc_feature_supported() to find out in
     * advance rather than by failing. */
    MC_EUNSUPPORTED = 801, /* CUDA_ERROR_NOT_SUPPORTED */
    /* library invariant violated (should not happen) */
    MC_EINTERNAL = 999, /* CUDA_ERROR_UNKNOWN */

    /* libmc-only statuses from here on.  1000 and 1002 are the research
     * paths' (MC_ETIMEOUT and MC_EHANG, mc_experimental.h). */
    /* driver ioctl failed */
    MC_EIOCTL = 1001,
    /* loaded NVIDIA driver does not exactly match the
     * private RM/UVM ABI targeted by this build */
    MC_EVERSION = 1003,
    /* the GPU's architecture has no backend in this
     * build, or the backend's classes are not present
     * on this device.  Reported before any
     * architecture-specific object is allocated. */
    MC_EARCH = 1004,
} mc_status_t;

/* The name of a status code, such as "MC_EINVAL", for diagnostics.  Never NULL:
 * a value outside the enum gives "MC_E_UNKNOWN". */
MC_API const char *mc_status_name(mc_status_t status);

/* ── Optional capabilities ────────────────────────────────────────────────
 *
 * Not every GPU can do everything libmc implements, and not every build
 * includes everything.  Ampere and Ada, for instance, have no BAR1 usermode
 * aperture at all, so there is nowhere to install a doorbell PTE -- which
 * means no FB carrier and nothing SM-authored, on any driver, forever.  That
 * is a property of the silicon, not a bug to work around.
 *
 * So features are queried rather than assumed.  A caller that needs one asks
 * first; a caller that does not care ignores this entirely and gets the
 * stable copy path, which every supported GPU provides.
 */
typedef enum {
    MC_FEAT_XFER_HOST = 0, /* host-authored CE copy; always available   */
    MC_FEAT_HOST_REGISTER, /* mc_host_register on caller-owned memory   */
    MC_FEAT_KERNEL_LAUNCH, /* mc_launch_kernel of a loaded cubin        */
    MC_FEAT_COUNT,         /* the stable features: those above          */
    /* Not a feature: makes every id below MC_FEAT_LIMIT, the research ones
     * of mc_experimental.h among them, a value of the type in C++ too. */
    MC_FEAT_RESERVED_ = 63
} mc_feature_t;

/* Every feature id is below this, so that MC_FEAT_BIT fits a uint64_t.  The
 * research features of mc_experimental.h are numbered from 32, apart from
 * the stable ones, so either list can grow without renumbering the other.
 * mc_feature_name gives "invalid" for an id this build has no feature for. */
#define MC_FEAT_LIMIT 64

#define MC_FEAT_BIT(f) (1ULL << (unsigned)(f))

/* Request every feature the GPU and build can provide. */
#define MC_FEATURES_ALL (~0ULL)

/* The features a caller wanting only synchronous host-authored copies needs.
 * Asking for just these skips bringing up the carrier VA spaces and their
 * channels entirely, which is most of what mc_init does. */
#define MC_FEATURES_BASIC (MC_FEAT_BIT(MC_FEAT_XFER_HOST) | MC_FEAT_BIT(MC_FEAT_HOST_REGISTER))

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MC_TYPES_H */
