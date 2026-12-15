---
functions: cuMipmappedArrayGetMemoryRequirements
family: copy
status: designed
probe: copy/mipmap
sections: cuMipmappedArrayGetMemoryRequirements
hardware: any
---

# cuMipmappedArrayGetMemoryRequirements

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMipmappedArrayGetMemoryRequirements.md`.

## libmc design

As for the 2D deferred array: store at create time, return without a call.

## Beyond libcuda

None.
