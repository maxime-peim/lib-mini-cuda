---
functions: cuMemSetAccess
family: vmm
status: designed
probe: vmm/partial
sections: cuMemSetAccess/fresh/
hardware: any
---

# cuMemSetAccess

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemSetAccess.md`.

## libmc design

- Tier `mc`: `mc_vmm_set_access(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size, mc_vmm_access_t access, unsigned gpu)`.
- Call `mcl_uvm_map_external` (`mcl.h:217`) for read-write. For read-only, fill
  `perGpuAttributes` and use `MCL_IOCTL` (`mcl.h:194`) directly.
- Record access in the mapping node, so `mc_vmm_get_access` (see `cuMemGetAccess`) answers
  without a driver call.

## Beyond libcuda

- idea: Access on a sub-range of a mapping. libcuda refuses it. The driver
  takes a sub-range in `UVM_MAP_EXTERNAL_ALLOCATION`, so libmc can set
  access per sub-range if the external range allows it. Not yet tested.
