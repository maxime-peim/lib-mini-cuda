---
functions: cuCtxGetExecAffinity, cuDeviceGetExecAffinitySupport
family: init
status: designed
probe: init/ctx_create
sections: cuCtxGetExecAffinity/
hardware: any (SM-count affinity: verify per part)
---

# cuCtxGetExecAffinity

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCtxExecAffinity.md`.

## libmc design

Do not add a separate affinity type. Green contexts (the `cuGreenCtx` card)
are the supported way to limit SMs, and `mc` should build on them.

## Beyond libcuda

None.
