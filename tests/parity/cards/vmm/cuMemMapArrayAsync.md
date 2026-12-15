---
functions: cuMemMapArrayAsync, cuMemMapArrayAsync_ptsz
family: vmm
status: designed
probe: vmm/sparse
sections: cuMemMapArrayAsync/
hardware: sparse CUDA arrays (SPARSE_CUDA_ARRAY_SUPPORTED, 1 on the A2)
---

# cuMemMapArrayAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemMapArrayAsync.md`.

## libmc design

- Tier `mc`, later. The sparse array is created by the copy-family code (`cuArray3DCreate`),
  so libmc needs that first. `mc_vmm_array_map(mc_ctx_t *ctx, mc_array_t *arr, const mc_tile_map_t *list, unsigned count)`
  would fill the tile records and call the UVM sparse path.

## Beyond libcuda

None until the refusal is explained.
