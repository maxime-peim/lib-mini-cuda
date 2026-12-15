---
functions: cuMemGetAccess
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemGetAccess/
hardware: any
---

# cuMemGetAccess

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemGetAccess.md`.

## libmc design

- Tier `mc`: `mc_vmm_get_access`, reading the access field of the mapping node. No driver
  call.

## Beyond libcuda

None.
