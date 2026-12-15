---
functions: cuCtxGetFlags, cuCtxSetFlags, cuCtxGetApiVersion, cuCtxGetId, cuCtxGetStreamPriorityRange
family: init
status: designed
probe: init/ctx_create
sections: cuCtxGetFlags/
hardware: any
---

# cuCtxGetFlags

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCtxProperties.md`.

## libmc design

Keep flags and id in `mc_ctx_t`. The priority range comes from the device
record (`cuDeviceAttribute`'s table).

## Beyond libcuda

None.
