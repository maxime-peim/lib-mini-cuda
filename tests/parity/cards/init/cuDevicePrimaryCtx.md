---
functions: cuDevicePrimaryCtxRetain, cuDevicePrimaryCtxRelease, cuDevicePrimaryCtxGetState, cuDevicePrimaryCtxSetFlags, cuDevicePrimaryCtxReset
family: init
status: implemented
probe: init/device_query
also: init/primary_reset
sections: cuDevicePrimaryCtx
hardware: any
---

# cuDevicePrimaryCtxRetain

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDevicePrimaryCtx.md`.

## libmc design

Decided 2026-12-12, superseding the 2026-12-09 draft:

- `mc_device_primary_ctx_retain(&ctx, dev)`, `_release(dev)`, `_reset(dev)`,
  `_get_state(dev, &flags, &active)` and `_set_flags(dev, flags)` take
  libcuda's arguments (`mc/include/mc/mc_device.h`, `mc/context/primary.c`).
  `mc_init` is `mc_device_primary_ctx_retain(&ctx, 0)`, and `mc_fini` of a
  primary context releases one reference. `mc_init_ex` stays libmc's
  `cuCtxCreate`: a context of the caller's own (`cuCtxCreate.md`).
- The primary context brings up what a libcuda program has: host copies,
  host registration and kernel launch. The research paths make their own
  context with `mc_init_ex`.
- One reference count, the flags and the state per device, in libmc's memory.
  Only the first retain, the last release and a reset reach the driver;
  `GetState` and `SetFlags` make no call, as libcuda's. The flags are kept and
  reported, not acted on.
- The context's struct is made at the first retain and never freed. A reset
  or the last release tears down what `mc_fini` of a context tears down and
  marks it destroyed; the next retain rebuilds into it. So, as libcuda
  (research `init/primary_reset`): the handle stays valid, work through it is
  `MC_ECONTEXT_DESTROYED` (709) with no driver call and no rebuild, the next
  retain returns the same handle, and the count survives the reset. Every
  public entry that takes a context checks this first (`MC_CTX_GUARD`). Only
  the context handle survives: its streams, events, modules, pools and
  allocations are freed by the teardown, as by `mc_fini`, and stay invalid
  after the next retain. A reset must not race other calls on the context;
  libcuda's threaded reset is not measured (research open question).
- The UVM VA space follows the GPU's holders, as libcuda's follows its memory
  pool: a teardown unregisters it unless something else holds it
  (`mc__gpu_release`; research `init/primary_reset_pool`). With no holder, the
  reset and the last release each send `PERF_BOOST` `0x10` and
  `UVM_UNREGISTER_GPU_VASPACE`, and the next retain `0x12` and
  `UVM_REGISTER_GPU_VASPACE`, as libcuda's.

Not measured, chosen: a release with no reference held is `MC_ECONTEXT`, and
work through a context its last release tore down is `MC_ECONTEXT_DESTROYED`
as after a reset. Which calls through a reset handle libcuda still answers is
measured only for `cuCtxGetDevice` (answers) and `cuMemAlloc` (709); libmc
refuses every one with 709.

## Beyond libcuda

None decided.

## Differences

- gap `cuDevicePrimaryCtxRetain/first`: the build is libmc's context build,
  not libcuda's channel model (`cuCtxCreate.md`, `cuCtxCreate/first`). The
  retain around it matches: `Retain/second`, `Release/first` and every
  `GetState` section match, with libcuda's results.
- gap `cuDevicePrimaryCtxRetain/after-reset`: the same build.
- gap `cuDevicePrimaryCtxRelease/last`: libmc's teardown, not libcuda's
  (`cuCtxCreate.md`, `cuCtxDestroy/first`); its `PERF_BOOST` `0x10` and
  `UVM_UNREGISTER_GPU_VASPACE` match.
- gap `cuDevicePrimaryCtxRelease/second`: the same teardown.
- gap `cuDevicePrimaryCtxReset/active`: the same teardown.
- intended `cuDevicePrimaryCtxRelease/last`: libmc does not issue
  `0x20800146` (`ReleaseComputeModeReservation` in the 615 generated code;
  no name in the open ctrl headers), nor `0x20800145` at the create, for the
  same reason as `cuCtxCreate.md`.
- quirk `cuDevicePrimaryCtxReset/active`: libcuda's reset sends `PERF_BOOST`
  with `flags=0x10` (`CMD_CLEAR | CUDA_YES`, `ctrl2080perf.h`), where the
  first create sends `flags=0x12` (`CMD_BOOST_TO_MAX | CUDA_YES`,
  `duration=0xffffffff`). libmc sends the same at the same points
  (`mc__gpu_acquire`, `mc__gpu_release`).

The `cuCtxSetCurrent` and `cuCtxGetCurrent` sections of `init/primary_reset` are
`mc_ctx_set_current` and `mc_ctx_get_current`, and `cuCtxGetDevice` has no libmc
function yet (`cuCtxStack.md`).
