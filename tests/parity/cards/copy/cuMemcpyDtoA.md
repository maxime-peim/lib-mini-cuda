---
functions: cuMemcpyDtoA
family: copy
status: designed
probe: copy/array
sections: cuMemcpyDtoA
hardware: any
---

# cuMemcpyDtoA

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyDtoA.md`.

## libmc design

libmc would add `mc_memcpy_to_array` and `mc_memcpy_from_array` in a new `mc/memory/array.c`, with the copy engine in block-linear mode. Both use the 1D form only, as libcuda's API does, so the 1D array is the first target. The 2D form waits on the 2D method encoding. The device source is an ordinary `mc_malloc_device` buffer, so no new check is needed on that side.

## Beyond libcuda

None measured.
