---
functions: cuArrayDestroy
family: copy
status: designed
probe: copy/array
sections: cuArrayDestroy
hardware: any
---

# cuArrayDestroy

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuArrayDestroy.md`.

## libmc design

`mc_free`'s array path, once `mc/memory/array.c` exists: unmap the external range, then free the memory object, and return the sub-block to the array allocator.

## Beyond libcuda

None.
