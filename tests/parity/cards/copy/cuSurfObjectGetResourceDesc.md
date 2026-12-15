---
functions: cuSurfObjectGetResourceDesc
family: copy
status: designed
probe: copy/texture
sections: cuSurfObjectGetResourceDesc
hardware: any
---

# cuSurfObjectGetResourceDesc

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuSurfObjectGetResourceDesc.md`.

## libmc design

Keep the descriptor in the slot's host record.

## Beyond libcuda

None.
