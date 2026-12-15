---
functions: cuMemAllocManaged
family: memory
status: parity
probe: memory/mem_managed_block
sections: cuMemAllocManaged/, cuDevicePrimaryCtxRetain/peer/, cuDevicePrimaryCtxRelease/peer/
also: memory/mem_states, memory/mem_claims_alloc, memory/mem_managed_peer
hardware: any
---

# cuMemAllocManaged

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemAllocManaged.md`.

## libmc design

`mc_malloc_managed(ctx, n)` places a piece of a managed block (`MC_BLOCK_MANAGED`, `mc/memory/block.c`) in managed windows of its own, with libcuda's calls (`mc__uvm_validate_va_range`, `mc__uvm_disable_read_duplication` in `mc/driver/uvm.c`). It takes no flag, since `CU_MEM_ATTACH_HOST` changed nothing at the driver. `mem_managed_block` matches libcuda in every section, copies included.

Copies need the UVM VA space allocated with `ENABLE_PAGE_FAULTING`, as libcuda's is (flags `0x48`): without it the copy engine's fault on CPU-resident managed pages is fatal to the channel (Xid 31) rather than serviced by UVM. libmc had set only `IS_EXTERNALLY_OWNED`.

libmc enables no peer access for managed memory, at context init or anywhere: with two contexts its managed allocations and frees make neither `NV50_P2P` nor `UVM_ENABLE_PEER_ACCESS`.

- The managed window uses the device windows' granule. Its size without pageable
  memory access (under gVisor) is not measured for managed memory.

## Beyond libcuda

- idea: The driver does not require managed ranges to sit apart from device
  memory: `UVM_VALIDATE_VA_RANGE` takes any range mapped from the UVM fd.
  One window for every kind would mean one allocator, at the cost of the
  placement the parity diff compares; libmc keeps libcuda's layout.

## Differences

- quirk: `CU_MEM_ATTACH_HOST` changes nothing at the driver.
- intended: `mc_malloc_managed` takes no attach flag, since the flag changed
  nothing.

- intended `cuMemAllocManaged/free/cuMemFreeHost` expects `CUDA_SUCCESS`:
  `mc_free` is libmc's one free and frees managed memory; libcuda's
  `cuMemFreeHost` refuses it (the user's choice, 2026-12-14).
- gap `cuMemAllocManaged/peer/first`: while a managed block lives and both
  GPUs have a context, libcuda holds the pair's peer access (`NV50_P2P` and
  `UVM_ENABLE_PEER_ACCESS`), made by the first block, dropped first thing by
  the free of the last (`cuMemFree/peer/second`, `cuMemFree/peer/after-revoke`),
  shared with pools' grants (`memory/mem_managed_peer`).  libmc makes none.
  Not implemented: a version holding the pair's link this way (the pools'
  `mc__gpu_peer_link`) made libmc's device-1 copies of managed memory read
  zeros in 2 to 3 of 10 runs on the A2, where libcuda's equivalent read the
  data in 8 of 8; the cause is not found.
- gap `cuMemAllocManaged/peer/again/first`: as `peer/first`.
- gap `cuMemAllocManaged/peer/piece/first`: as `peer/first`, for a piece.
- gap `cuMemAllocManaged/peer/on-device-1`: as `peer/first`, on device 1's
  context.
- gap `cuMemAllocManaged/2MiB/first`: as `peer/first` (`memory/mem_claims_alloc`).
- gap `cuMemAllocManaged/out-of-memory`: as `peer/first`, at 32 GiB.
- gap `cuMemAllocManaged/out-of-memory/1TiB`: as `peer/first`, at 1 TiB.
- gap `cuMemAllocManaged/free/cuMemFree`: libcuda's `UVM_DISABLE_PEER_ACCESS`
  and the object's `RM_FREE` at the last block's free (`peer/first`).
- gap `cuDevicePrimaryCtxRetain/peer/while-managed`: libcuda's retain of the
  second GPU enables the pair's peer access while managed memory lives, and
  its release disables it (`cuDevicePrimaryCtxRelease/peer/while-managed`);
  libmc does neither, and its context build differs besides
  (`init/cuDevicePrimaryCtx.md`).
- gap `cuDevicePrimaryCtxRelease/peer/while-managed`: as above.
