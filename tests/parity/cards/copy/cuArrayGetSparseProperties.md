---
functions: cuArrayGetSparseProperties
family: copy
status: designed
probe: copy/array
sections: cuArrayGetSparseProperties
hardware: sparse CUDA arrays (`CU_DEVICE_ATTRIBUTE_SPARSE_CUDA_ARRAY_SUPPORTED`; `MC_FEAT_SPARSE_ARRAY`, proposed)
---

# cuArrayGetSparseProperties

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuArrayGetSparseProperties.md`.

## libmc design

Read the geometry from the attribute set at init and store it with the array; return it without a call. Gate the sparse create on `MC_FEAT_SPARSE_ARRAY` (proposed).

## Beyond libcuda

None.
