---
functions: cuLibraryEnumerateKernels, cuLibraryGetGlobal, cuLibraryGetKernel, cuLibraryGetKernelCount, cuLibraryGetManaged, cuLibraryGetModule, cuLibraryGetUnifiedFunction
family: module
status: measured
probe: module/library
sections: cuLibraryGet
hardware: any
---

# cuLibraryGetKernel

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuLibraryGetKernel.md`.

## libmc design

- **Tier.** `mc`. Same as the module lookup: the kernel records of the
  library's module. Add `mc_library_get_kernel`, `mc_library_kernel_count`,
  `mc_library_enumerate`, `mc_library_get_global`.
- **Unified functions.** Out of scope until a host-side registration API
  exists in libmc.

## Beyond libcuda

None.
