---
functions: cuArrayGetDescriptor
family: copy
status: designed
probe: copy/array
sections: cuArrayGetDescriptor
hardware: any
---

# cuArrayGetDescriptor

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuArrayGetDescriptor.md`.

## libmc design

Store the descriptor in the array's `mc_alloc_t`-like record at create time and return it. No driver call.

## Beyond libcuda

None.
