---
functions: cuCtxGetCacheConfig, cuCtxSetCacheConfig, cuCtxGetSharedMemConfig, cuCtxSetSharedMemConfig, cuCtxResetPersistingL2Cache
family: init
status: designed
probe: init/ctx_create
sections: cuCtxGetCacheConfig/
hardware: any
---

# cuCtxGetCacheConfig

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCtxCache.md`.

## libmc design

Store the preferences in `mc_ctx_t`; apply them where the kernel is launched
(carveout in the launch descriptor). Do not invent a driver control for
them.

## Beyond libcuda

- idea: Report honestly: libcuda's get returns the value it stored, even
  when the effect is not visible. A `mc` get could return what the hardware
  is set to, which the driver may not expose.
