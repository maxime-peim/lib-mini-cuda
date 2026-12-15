---
functions: cuArrayGetPlane
family: copy
status: designed
probe: copy/array
sections: cuArrayGetPlane
hardware: planar CUDA arrays (refused on the A2; `MC_FEAT_PLANAR_ARRAY`, proposed)
---

# cuArrayGetPlane

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuArrayGetPlane.md`.

## libmc design

Return the plane view from the planar array's record. The planar allocation itself waits on a device that accepts planar arrays.

Refused on the A2 with driver 615.71.09; the device that accepts planar arrays is not known.

## Beyond libcuda

None until the success path is measured.
