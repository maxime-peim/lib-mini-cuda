---
functions: cuTensorMapReplaceAddress
family: copy
status: designed
probe: copy/tensormap
sections: cuTensorMapReplaceAddress
hardware: sm_90 (Hopper) for TMA; refused on the A2 (`MC_FEAT_TENSOR_MAP`, proposed)
---

# cuTensorMapReplaceAddress

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuTensorMapReplaceAddress.md`.

## libmc design

Rewrite the address field in place. The rebind is a host write that makes the TMA descriptor cheap to reuse across buffers, which is the point of the call.

## Beyond libcuda

None: keep one map per tile shape and rebind per buffer, rather than
encoding per buffer. That is the libcuda usage the call exists for; no
further gain claimed.
