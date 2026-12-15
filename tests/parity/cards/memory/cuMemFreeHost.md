---
functions: cuMemFreeHost
family: memory
status: parity
probe: memory/mem_host
sections: cuMemFreeHost/
also: memory/mem_claims_host, memory/mem_states, memory/mem_claims_alloc
hardware: any
---

# cuMemFreeHost

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemFreeHost.md`.

## libmc design

`mc_free` (`mc/memory/alloc.c`) handles device and host pointers through the same table lookup, and waits for the context's queued work first, as `cuMemFreeHost` does (`mem_host_block`: `cuMemFreeHost/unrelated-busy/*`). A piece of a host block frees with 0 calls until the block's last piece, which makes libcuda's `UVM_FREE`, `RM_FREE` and the `PROT_NONE` re-reservation (`mc__block_free`). A write-combined block releases as libcuda's does: `UVM_FREE`, `RM_UNMAP_MEMORY`, the re-reservation, `RM_FREE`.

## Beyond libcuda

None: with the sub-allocator in `cuMemAllocHost.md`, the free of a small
pinned piece costs nothing until the block is empty. Keeping blocks alive
across frees is cheap for pinned memory because the pages stay pinned
anyway; this is a choice the driver leaves open.

## Differences

- intended `cuMemFreeHost/registered` expects `CUDA_SUCCESS`: `mc_free` frees
  registered memory too, unregistering it; libcuda's `cuMemFreeHost` refuses
  it (`memory/mem_claims_host`; one free, the user's choice).
- intended `cuMemFreeHost/after-cuMemFree` expects `CUDA_ERROR_INVALID_VALUE`:
  the `mc_free` before it freed the pinned pointer, which libcuda's
  `cuMemFree` refuses (`cuMemFree.md`, `cuMemFree/alloc-host`).
