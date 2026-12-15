---
functions: cuStreamGetGreenCtx, cuStreamGetDevResource
family: stream
status: designed
probe: stream/attr
sections: cuStreamGet
hardware: green contexts (partitioned device)
---

# cuStreamGreenCtx

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamGreenCtx.md`.

## libmc design

libmc has no green contexts. Gate on a feature flag for partitioned devices (proposed `MC_FEAT_GREEN_CONTEXT`); on
the A2 the call returns NULL and an SM count of 10 for the full device.

## Beyond libcuda

None.

## Differences

- gap `cuStreamGetGreenCtx/default`: libmc has no green contexts; libcuda returns `CUDA_SUCCESS` and a NULL green context
  for a stream made without one on the A2 (`stream/attr`, measured).
- gap `cuStreamGetDevResource/sm`: libmc has no device resources; libcuda returns `CUDA_SUCCESS` and an SM count of 10 on
  the A2 (`stream/attr`, measured).
