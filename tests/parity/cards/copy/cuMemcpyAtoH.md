---
functions: cuMemcpyAtoH, cuMemcpyAtoHAsync
family: copy
status: designed
probe: copy/array
sections: cuMemcpyAtoH
hardware: any
---

# cuMemcpyAtoH

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyAtoH.md`.

## libmc design

libmc would add `mc_memcpy_to_array` and `mc_memcpy_from_array` in a new `mc/memory/array.c`, with the copy engine in block-linear mode. Both use the 1D form only, as libcuda's API does, so the 1D array is the first target. The 2D form waits on the 2D method encoding.

## Beyond libcuda

None measured.
