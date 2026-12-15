---
functions: cuSurfRefSetArray
family: copy
status: designed
probe: copy/texture
sections: cuSurfRefSetArray
hardware: any
---

# cuSurfRefSetArray

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuSurfRefSetArray.md`.

## libmc design

A surface reference is a record bound to a surface object. Bind creates the object once.

## Beyond libcuda

None.
