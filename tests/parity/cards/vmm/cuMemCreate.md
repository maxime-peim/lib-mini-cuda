---
functions: cuMemCreate
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemCreate/
hardware: any for pinned device memory; compression, GPUDirect RDMA, host location and fabric each need their own gate (see Hardware gates)
---

# cuMemCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemCreate.md`.

## libmc design

- Tier `mcl`: `mcl_rm_alloc` (`mc/include/mc/mcl.h:121`) already makes the call. Build the
  `NV_MEMORY_ALLOCATION_PARAMS` and attribute words with the `DRF_*` macros.
- Tier `mc`: `mc_vmm_handle_create(mc_ctx_t *ctx, size_t size, const mc_vmm_prop_t *prop, mc_vmm_handle_t *out)`
  validates the size against `mc_vmm_granularity`, records the handle (size, location,
  export types, compression, RDMA flag) in the handle table, and returns it.
- Refuse non-granule sizes in `mc` before the ioctl, as libcuda does.

## Beyond libcuda

- idea: A per-handle page size (see `cuMemGetAllocationGranularity`).
- idea: Compression is allowed on this device
  (`GENERIC_COMPRESSION_SUPPORTED=1`), and the compressible handle was
  created. The `cuda.h:4456-4464` note says compressed memory "may not be
  mappable on all devices" and that applications should query the handle to
  check. libmc can read back the RM attribute instead of trusting the
  request. Not yet measured.
