---
functions: cuMemsetD16, cuMemsetD16Async
family: copy
status: designed
probe: copy/memset
sections: cuMemsetD16
hardware: any
---

# cuMemsetD16

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemsetD16.md`.

## libmc design

libmc has no memset. Add `mc__write_remap_methods` in `mc/hal/methods.c` beside `mc__write_transfer_methods`, set the constant and the component fields from the element width, and publish on the copy channel. The new public entry is `mc_memset` (and `mc_memset_async`), with the same `resolve` step as `resolve_copy`.

## Beyond libcuda

- idea: As for `cuMemsetD8`.
