---
functions: cuMemRetainAllocationHandle
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemRetainAllocationHandle/
hardware: any
---

# cuMemRetainAllocationHandle

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemRetainAllocationHandle.md`.

## libmc design

- Tier `mc`: `mc_vmm_retain_by_addr(mc_ctx_t *ctx, void *addr, mc_vmm_handle_t *out)`. Look up
  the mapping node that contains `addr`, return its handle, and increment the count.

## Beyond libcuda

None.
