---
functions: cuMemGetLocationInfo
family: memory
status: designed
probe: none
hardware: unknown; the symbol is exported by libcuda but not declared in cuda.h
---

# cuMemGetLocationInfo

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemGetLocationInfo.md`.

## libmc design

Not designed. Its purpose is a guess; `cuMemGetAttribute` is in the same position.

## Beyond libcuda

None until the signature is known.
