---
functions: cuTexObjectDestroy
family: copy
status: designed
probe: copy/texture
sections: cuTexObjectDestroy
hardware: any
---

# cuTexObjectDestroy

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuTexObjectDestroy.md`.

## libmc design

Return the pool slot to the free list. No call.

## Beyond libcuda

None.
