---
functions: cuMemcpy2D, cuMemcpy2DAsync, cuMemcpy2DUnaligned
family: copy
status: designed
probe: copy/memcpy_pitched
sections: cuMemcpy2D
hardware: any
---

# cuMemcpy2D

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpy2D.md`.

## libmc design

`mc__write_transfer_methods` (`mc/hal/methods.c:99`) writes a 1D copy. A 2D copy sets `MULTI_LINE_ENABLE` and writes the line count and the pitches. Add it as `mc__write_transfer2d_methods` beside the 1D writer once the method addresses are settled.

## Beyond libcuda

- idea: Pitched copies can run as a batch of 1D copies when the rows are
  contiguous, which libmc can detect. That saves a method header per row
  only if the device accepts the 1D form for the same bytes; measure before
  claiming.
