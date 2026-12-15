---
functions: cuMipmappedArrayGetLevel
family: copy
status: designed
probe: copy/mipmap
sections: cuMipmappedArrayGetLevel
hardware: any
---

# cuMipmappedArrayGetLevel

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMipmappedArrayGetLevel.md`.

## libmc design

Keep a per-level view record at create time, pointing into the chain's block. Return it without a call.

## Beyond libcuda

None.
