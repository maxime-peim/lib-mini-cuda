---
functions: cuTensorMapEncodeIm2colWide
family: copy
status: designed
probe: copy/tensormap
sections: cuTensorMapEncodeIm2colWide
hardware: sm_90 (Hopper) for TMA; encoding refused on the A2 (`MC_FEAT_TENSOR_MAP`, proposed)
---

# cuTensorMapEncodeIm2colWide

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuTensorMapEncodeIm2colWide.md`.

## libmc design

The encoder is host-only arithmetic. Build it in `mc/module/tensormap.c` with the same argument checks as the driver's order (rank first, then the device). Verify the 128 bytes against the driver's own output on sm_90 hardware, where the encoder works. Until then the encoder is tested on the rank and stride checks alone.

## Beyond libcuda

None measured.
