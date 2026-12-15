---
functions: cuTensorMapEncodeTiled
family: copy
status: designed
probe: copy/tensormap
sections: cuTensorMapEncodeTiled
hardware: sm_90 (Hopper) for TMA; encoding refused on the A2 (`MC_FEAT_TENSOR_MAP`, proposed)
---

# cuTensorMapEncodeTiled

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuTensorMapEncodeTiled.md`.

## libmc design

The encoder is host-only arithmetic. Build it in `mc/module/tensormap.c` with the same argument checks as the driver's order (rank first, then the device). Verify the 128 bytes against the driver's own output on sm_90 hardware, where the encoder works. Until then the encoder is tested on the rank and stride checks alone.

## Beyond libcuda

- idea: A host-side encoder with a cache keyed on the arguments avoids
  re-encoding a map that is used repeatedly. libcuda does not show a cache
  in the trace; the cache is a userspace choice, so the difference is
  measurable only with a timing probe.
