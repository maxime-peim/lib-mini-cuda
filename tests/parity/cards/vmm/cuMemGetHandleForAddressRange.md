---
functions: cuMemGetHandleForAddressRange
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemGetHandleForAddressRange/
hardware: any (DMA-BUF import into another stack depends on that stack)
---

# cuMemGetHandleForAddressRange

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemGetHandleForAddressRange.md`.

## libmc design

- Tier `mcl`: an `mcl_ioctl` wrapper for `NV_ESC_EXPORT_TO_DMABUF_FD` with the struct
  above, filled from the handles of the mapping nodes covering `[dptr, dptr+size)`.
- Tier `mc`: `mc_vmm_export_range(mc_ctx_t *ctx, CUdeviceptr va, size_t size, int *fd)`.

## Beyond libcuda

- idea: A sub-range export. libcuda's call takes any range, and the driver's
  object list accepts several objects. libmc could export a granule range
  without the whole mapping. Not tested.
