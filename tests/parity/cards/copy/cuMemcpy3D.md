---
functions: cuMemcpy3D, cuMemcpy3DAsync
family: copy
status: designed
probe: copy/memcpy_pitched
sections: cuMemcpy3D
hardware: any
---

# cuMemcpy3D

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpy3D.md`.

## libmc design

`mc__write_transfer_methods` (`mc/hal/methods.c:99`) writes a 1D copy. A 2D copy sets `MULTI_LINE_ENABLE` and writes the line count and the pitches. Add it as `mc__write_transfer2d_methods` beside the 1D writer once the method addresses are settled.

A 3D copy is a loop of 2D copies over the layers, so one 2D writer serves both.

## Beyond libcuda

None measured.
