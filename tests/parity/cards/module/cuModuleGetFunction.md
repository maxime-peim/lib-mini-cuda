---
functions: cuModuleGetFunction, cuModuleGetFunctionCount, cuModuleEnumerateFunctions, cuModuleGetGlobal, cuModuleGetSurfRef, cuModuleGetTexRef, cuModuleGetLoadingMode
family: module
status: measured
probe: module/load
sections: cuModuleGet
hardware: any
---

# cuModuleGetFunction

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuModuleGetFunction.md`.

## libmc design

- **Tier.** `mc`. `mc_module_get_function` (`mc/module/module.c:556`) is a
  linear scan of the module's function table, which is the same answer.
- **Gap.** libmc has no `mc_module_get_global`, no function count or
  enumeration, and no texture or surface lookup. The global lookup needs the
  globals block from `cuModuleLoad`, so it follows that design.
- **Mode.** Read `CUDA_MODULE_LOADING` once at `mc_init` and expose it through
  `mc_module_loading_mode`, so a caller can tell which policy is in force.

## Beyond libcuda

None. Lookups are already free. A hash table in place of the linear scan
would help only for modules with thousands of kernels.
