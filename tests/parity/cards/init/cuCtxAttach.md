---
functions: cuCtxAttach, cuCtxDetach
family: init
status: designed
probe: init/ctx_misc
sections: cuCtxAttach/
hardware: any
---

# cuCtxAttach

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCtxAttach.md`.

## libmc design

Not needed. `mc_init` already binds the context; a caller that wants a
second reference should use the `mc_ctx_t` handle.

## Beyond libcuda

None.
