---
functions: cuMipmappedArrayCreate
family: copy
status: designed
probe: copy/mipmap
sections: cuMipmappedArrayCreate
hardware: any
---

# cuMipmappedArrayCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMipmappedArrayCreate.md`.

## libmc design

Allocate the chain as one block with per-level offsets, in the array allocator. `cuMipmappedArrayGetLevel` returns views into it (see below).

## Beyond libcuda

- idea: The chain takes a 2 MiB block like any array. Packing small chains
  into smaller pages is a libmc option, untested.
