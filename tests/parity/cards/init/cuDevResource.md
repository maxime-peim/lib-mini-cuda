---
functions: cuDeviceGetDevResource, cuCtxGetDevResource, cuDevResourceGenerateDesc, cuDevSmResourceSplit, cuDevSmResourceSplitByCount
family: init
status: designed
probe: init/green_ctx
sections: cuDev
hardware: any (SM partitioning is per part; the A2 supports it)
---

# cuDeviceGetDevResource

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDevResource.md`.

## libmc design

Tier `mc`: the split is a pure function of the SM map `mc` already reads for
its architecture descriptor. Keep it host-side; expose the groups in the
device record. Build the descriptor only when a green context is created.

## Beyond libcuda

- idea: Split on the SM map directly, including non-uniform GPC layouts. The
  measured split (2/2/2/2 + 2) is what libcuda returns for this map; the
  rule for an odd map is not measured.
