---
functions: cuCtxGetLimit, cuCtxSetLimit
family: init
status: designed
probe: init/ctx_create
sections: cuCtxSetLimit/
hardware: any
---

# cuCtxGetLimit

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCtxLimit.md`.

## libmc design

Proposed, not decided: `mc_ctx_t` stores the limit. The buffer is allocated
lazily, when a launch first needs local memory or needs more than the current
buffer holds, so a `cuCtxSetLimit` with no launch makes no driver call.

## Beyond libcuda

- idea: Lazy stack allocation: `cuCtxSetLimit` makes the driver calls at the
  set. A lazy `mc` records the size and allocates at launch, so a limit set
  before any launch costs no driver call.

## Differences

- gap `cuCtxSetLimit/stack`: libmc has no stack limit yet. When added, it will
  allocate lazily (see Beyond), so the five calls above do not all appear.
- quirk `cuCtxSetLimit/stack`: libcuda frees the 24 MiB buffer and allocates
  40 MiB at the set, so the device holds a larger buffer after the call even
  though no kernel has run (measured: the call sequence).
