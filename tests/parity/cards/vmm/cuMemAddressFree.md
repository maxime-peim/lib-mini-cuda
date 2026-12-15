---
functions: cuMemAddressFree
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemAddressFree/
hardware: any
---

# cuMemAddressFree

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemAddressFree.md`.

## libmc design

- Tier `mc`: `mc_vmm_address_free(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size)`. Refuse if
  any mapping overlaps the range, with the same check libcuda makes, but before any ioctl.
- Return the range to the anchored pool so the CPU VA can be reused.

## Beyond libcuda

None.
