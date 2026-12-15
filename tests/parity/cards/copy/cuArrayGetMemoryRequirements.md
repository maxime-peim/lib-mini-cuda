---
functions: cuArrayGetMemoryRequirements
family: copy
status: designed
probe: copy/array
sections: cuArrayGetMemoryRequirements
hardware: any
---

# cuArrayGetMemoryRequirements

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuArrayGetMemoryRequirements.md`.

## libmc design

Store the requirement at create time for deferred arrays and return it. Deferred mapping is the path a sparse or virtual array would take; it is not needed for the copy family's first pass.

## Beyond libcuda

None.
