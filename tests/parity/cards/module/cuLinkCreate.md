---
functions: cuLinkCreate, cuLinkAddData, cuLinkAddFile, cuLinkComplete, cuLinkDestroy
family: module
status: measured
probe: module/link
sections: cuLink
hardware: any
---

# cuLinkCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuLinkCreate.md`.

## libmc design

- **Tier.** `mc`. No linker in libmc. A linker would be a `mc_link_state_t`
  holding the inputs, calling the PTX compiler library, and returning the
  cubin for `mc_module_load_data`.
- **Dependency.** Linking PTX needs `libnvidia-ptxjitcompiler`, a driver
  component, so the design depends on the installed driver. The CUDA-version
  gate of the ptxas output applies.

## Beyond libcuda

- idea: Cache the linked cubin by a hash of the inputs, in memory, and on
  disk under a libmc-owned directory. libcuda's disk cache is in
  `~/.nv/ComputeCache` and is written without a trace event (open question).
