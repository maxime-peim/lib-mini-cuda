---
functions: cuCtxSynchronize, cuCtxRecordEvent, cuCtxWaitEvent
family: init
status: designed
probe: init/ctx_misc
sections: cuCtxRecordEvent/
hardware: any
---

# cuCtxSynchronize

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCtxSync.md`.

## libmc design

`mc_ctx_synchronize` polls the channels' completion semaphores in `mc`. The
record and wait calls map to stream events in the stream family.

## Beyond libcuda

None measured.
