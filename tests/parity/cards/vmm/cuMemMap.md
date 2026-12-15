---
functions: cuMemMap
family: vmm
status: designed
probe: vmm/partial
sections: cuMemMap/fresh/
hardware: any
---

# cuMemMap

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemMap.md`.

## libmc design

- Tier `mc`: `mc_vmm_map(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size, size_t offset, mc_vmm_handle_t h, unsigned flags, ...)`.
- Validate in `mc` before any ioctl: `offset + size <= handle size`; `va` inside a
  reservation and not overlapping another mapping; `size` and `offset` multiples of the
  handle's page size; `flags == 0`.
- Record the mapping as a node in the range table. The driver call is made at
  `mc_vmm_set_access`, through `mcl_uvm_map_external` (`mc/include/mc/mcl.h:217`), which
  already takes `offset`. No new `mcl` call is needed.

- Check: `mcl_uvm_map_external` with `offset = granule`, contents compared with a
  whole-handle view. This decides whether the driver rule holds in practice, not only
  in source.

## Beyond libcuda

- idea: Sub-range mapping: map granules `[k, k+n)` of a handle at `va`. The
  driver permits it (above). libcuda refuses it (`NOT_SUPPORTED`).
- idea: Several views of one handle at different offsets, not only at offset
  0.
- idea: Sub-2 MiB views: legal, but with smaller page-table entries. libmc
  should warn or refuse by default and let the caller choose.
