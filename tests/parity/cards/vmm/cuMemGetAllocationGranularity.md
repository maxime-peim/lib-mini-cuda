---
functions: cuMemGetAllocationGranularity
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemGetAllocationGranularity/
hardware: any
---

# cuMemGetAllocationGranularity

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemGetAllocationGranularity.md`.

## libmc design

- Tier `mc`. Add `mc_vmm_granularity(mc_ctx_t *ctx, const mc_vmm_prop_t *prop, mc_vmm_gran_t option, size_t *out)`
  in a new `mc/include/mc/mc_vmm.h`. Return the size the RM page size selects, from one
  table, so `mc_vmm_handle_create` and this query cannot disagree.
- No driver call is needed. Keep the value per device in the context.

- `mc_vmm_granularity` must not be called when `mc_feature_supported(ctx, MC_FEAT_VMM)`
  is false.
- Check: `mcl_rm_alloc` with `PAGE_SIZE_BIG`, mapped through `mcl_uvm_map_external`,
  for a 64 KiB granularity on pinned device handles.

## Beyond libcuda

- idea: A page size chosen per handle. For small, long-lived buffers 64 KiB
  pages waste less than 2 MiB (the cuMemAlloc card makes the same point for
  sub-allocation). The driver permits the attribute (`nvos.h:1066`). The
  probe has not tested a 64 KiB `cuMemCreate`, so this stays a design, not a
  result.
