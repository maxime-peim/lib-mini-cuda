---
functions: cuMemcpy3DWithAttributesAsync
family: copy
status: designed
probe: copy/memcpy_batch
sections: cuMemcpy3DWithAttributesAsync
hardware: any
---

# cuMemcpy3DWithAttributesAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpy3DWithAttributesAsync.md`.

## libmc design

The 2D writer with the op's access order. See `cuMemcpy3DBatchAsync`.

## Beyond libcuda

None.
