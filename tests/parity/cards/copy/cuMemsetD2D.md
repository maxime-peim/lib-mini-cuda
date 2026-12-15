---
functions: cuMemsetD2D8, cuMemsetD2D8Async, cuMemsetD2D16, cuMemsetD2D16Async, cuMemsetD2D32, cuMemsetD2D32Async
family: copy
status: designed
probe: copy/memset
sections: cuMemsetD2D
hardware: any
---

# cuMemsetD2D

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemsetD2D.md`.

## libmc design

libmc has no memset. Add `mc__write_remap_methods` in `mc/hal/methods.c` beside `mc__write_transfer_methods`, set the constant and the component fields from the element width, and publish on the copy channel. The new public entry is `mc_memset` (and `mc_memset_async`), with the same `resolve` step as `resolve_copy`.

The 2D fill is the remap writer with the line count. It depends on the same 2D method encoding as `cuMemcpy2D`.

## Beyond libcuda

- idea: As for `cuMemsetD8`.
