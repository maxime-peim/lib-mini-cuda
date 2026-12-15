---
functions: cuCoredumpGetAttribute, cuCoredumpGetAttributeGlobal, cuCoredumpSetAttribute, cuCoredumpSetAttributeGlobal, cuCoredumpRegisterStartCallback, cuCoredumpRegisterCompleteCallback, cuCoredumpDeregisterStartCallback, cuCoredumpDeregisterCompleteCallback
family: init
status: designed
probe: init/host_only
sections: cuCoredump
hardware: any (GPU core dumps need the driver's dump support)
---

# cuCoredumpGetAttribute

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCoredump.md`.

## libmc design

Defer. A `mc` coredump is useful only after a kernel can fault (the
`MC_EFAULT` path, `mc/include/mc/mc.h:71`). Store the settings and callbacks
in `mc_ctx_t`, and hand them to the driver when the exception path needs them.

## Beyond libcuda

None measured.
