---
functions: cuSurfObjectCreate
family: copy
status: designed
probe: copy/texture
sections: cuSurfObjectCreate
hardware: any
---

# cuSurfObjectCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuSurfObjectCreate.md`.

## libmc design

A surface pool beside the texture pool, with the same allocator. Gate the surface path on the array flag, which is a create-time property.

## Beyond libcuda

None.
