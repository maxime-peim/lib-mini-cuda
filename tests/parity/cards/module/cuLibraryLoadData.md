---
functions: cuLibraryLoadData, cuLibraryLoadFromFile, cuLibraryUnload
family: module
status: measured
probe: module/library
sections: cuLibraryLoad
hardware: any
---

# cuLibraryLoadData

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuLibraryLoadData.md`.

## libmc design

- **Tier.** `mc`. No library API exists in libmc. A `mc_library_t` wrapping
  `mc_module_t` is the simplest design: the same code path, the same lazy
  policy, and `mc_library_load_file` reading the path with `open` and
  `mc_module_load_data`.
- **Lazy policy.** Load the image and parse it at load time (no device
  allocation); allocate on first kernel lookup. See `cuKernelGetFunction`.

## Beyond libcuda

- idea: Parse and validate the image at load, reporting a refusal
  synchronously, which libcuda does not in the probe. Today libmc's
  `MC_EUNSUPPORTED` at load for a relocated or variable section
  (`unsupported_section` in `mc/module/cubin.c`) is a missing feature, not
  this gain: libcuda loads such images.
