---
functions: cuGreenCtxCreate, cuGreenCtxDestroy, cuGreenCtxGetId, cuGreenCtxGetDevResource, cuGreenCtxRecordEvent, cuGreenCtxWaitEvent, cuGreenCtxStreamCreate, cuCtxFromGreenCtx
family: init
status: designed
probe: init/green_ctx_cold
sections: cuGreenCtx
hardware: any (green contexts: verify per part; the A2 creates them)
---

# cuGreenCtxCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuGreenCtx.md`.

## libmc design

Tier `mc`: a green context is an `mc_ctx_t` built from a SM descriptor
(see `cuDevResource`), sharing the device's address space. Reuse the
context path (`mc_init_ex` in `mc/include/mc/mc.h:239`) rather than a second
channel builder.

## Beyond libcuda

- idea: Green contexts without the full channel set: libcuda's cold create
  makes 16 channels. A `mc` green context needs only the streams it will use
  (see `cuCtxCreate`), for the same reason.
