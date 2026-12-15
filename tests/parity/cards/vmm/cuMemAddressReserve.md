---
functions: cuMemAddressReserve
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemAddressReserve/
hardware: any
---

# cuMemAddressReserve

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemAddressReserve.md`.

## libmc design

- Tier `mc`: `mc_vmm_reserve(mc_ctx_t *ctx, size_t size, size_t align, CUdeviceptr hint, mc_vmm_va_t *out)`.
- Allocate from the same anchored VA pool as `mc_malloc_device` (`MC_VAS_UVM`). The
  Paper-F1 invariant (CPU VA equals GPU VA for UVM host mappings, from `AGENTS.md`)
  rules out an arbitrary `mmap`. Reserve the CPU range with `PROT_NONE` from the pool,
  then hand the same address to UVM.
- Keep the reservation in the range table, with a state of reserved, partly mapped or
  mapped.

## Beyond libcuda

None yet. The alignment and hint arguments are not measured; libmc should honour
`alignment` where libcuda does, which the next probe will show.
