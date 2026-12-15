---
functions: cuMemGetAllocationPropertiesFromHandle
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemGetAllocationPropertiesFromHandle/
hardware: any
---

# cuMemGetAllocationPropertiesFromHandle

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemGetAllocationPropertiesFromHandle.md`.

## libmc design

- Tier `mc`: `mc_vmm_handle_props(mc_ctx_t *ctx, mc_vmm_handle_t h, mc_vmm_prop_t *out)`.
  Return the stored properties, and, for the fields the driver can change (compression,
  page size), the value read back from the RM object's attributes.

- Check: create a compressible handle, then read its `NV01_MEMORY_LOCAL_USER`
  attributes through the twin.

## Beyond libcuda

- idea: Report what the driver granted, not what was requested. The
  `cuda.h:4456-4464` note says applications should check compressibility
  this way. libcuda returns the request. libmc can return the grant, once
  the RM read-back is measured.
