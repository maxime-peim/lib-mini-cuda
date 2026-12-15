---
functions: cuMemUnmap
family: vmm
status: designed
probe: vmm/partial
sections: cuMemUnmap/fresh/
hardware: any
---

# cuMemUnmap

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemUnmap.md`.

## libmc design

- Tier `mcl`: `mcl_uvm_unmap_external(uvm_fd, uuid, base, length)` (`mc/include/mc/mcl.h:209`)
  exists.
- Tier `mc`: `mc_vmm_unmap(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size)` splits the
  mapping node at the range edges, calls `mcl_uvm_unmap_external` for the range, and
  frees the external range (`UVM_FREE`) only when no mapping is left in it.
- If the handle was released while mapped, the handle's last unmap runs the `RM_FREE`
  (see `cuMemRelease`).

- Check: `mcl_uvm_unmap_external` on the front granule, then read through the rest
  and remap the granule.

## Beyond libcuda

- idea: Partial unmap (above). It makes remapping a granule possible without
  tearing down the whole view.
