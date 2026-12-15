---
functions: cuMemRelease
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemRelease/
hardware: any
---

# cuMemRelease

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemRelease.md`.

## libmc design

- Tier `mc`: `mc_vmm_handle_release` decrements the handle record. The `RM_FREE`
  (`mcl_rm_free`, `mcl.h:126`) runs when the count reaches zero, and the count includes
  each mapping. Match libcuda's behaviour exactly so a release-while-mapped is not an
  error.
- A handle that is released while mapped stays in the table as "pending free". The last
  `mc_vmm_unmap` completes the free.

- Check: `mcl_rm_free` on a mapped handle, with a check on the returned status.

## Beyond libcuda

None. libcuda's behaviour is correct and the driver does not need a different order.
Make the pending-free state explicit in libmc's table so the failure modes are visible.
