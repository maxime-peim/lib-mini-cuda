---
functions: cuKernelGetFunction, cuKernelGetLibrary, cuKernelGetName, cuKernelGetParamCount, cuKernelGetParamInfo, cuKernelGetAttribute, cuKernelSetAttribute, cuKernelSetCacheConfig
family: module
status: measured
probe: module/library
sections: cuKernel
hardware: any
---

# cuKernelGetFunction

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuKernelGetFunction.md`.

## libmc design

- **Tier.** `mc`. `mc_module_get_function` already returns a kernel record,
  and the library handle maps to a `mc_module_t`.
- **Policy.** Adopt the LAZY policy: instantiate a module (its globals and,
  once a heap exists, its code) on the first kernel lookup, and keep
  `cuLibraryLoadData` free of device allocations. See the lazy-loading policy
  in `cards/module/README.md`.
- **Gap.** The kernel query functions are absent in libmc.

## Beyond libcuda

- idea: Instantiate per kernel, not per module, for a library with many
  kernels: libcuda's 2 MiB granularity means a library that exports 100
  kernels, of which a process launches 2, could load only the code of those
  two (if the code is per-kernel; the trace shows one allocation per module,
  so this is open).
