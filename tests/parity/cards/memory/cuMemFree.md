---
functions: cuMemFree
family: memory
status: parity
probe: memory/mem_block
sections: cuMemFree/
also: memory/mem_managed_block, memory/mem_edges, memory/mem_states, memory/mem_claims_alloc, memory/mem_claims_pool, memory/mem_claims_host, memory/mem_alloc, memory/mem_info
hardware: any
---

# cuMemFree

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemFree.md`.

## libmc design

`mc_free` matches every measured behaviour: `parity diff memory/mem_block`
reports every `cuMemFree` section the same, natively and under gVisor.

- `mc__block_free` (`mc/memory/block.c`) clears the piece's 512-byte units
  in its block and releases the block with its last piece: unregister,
  `UVM_FREE`, `RM_FREE`, in libcuda's order.
- `window_release_if_empty` unmaps a kernel-placed window with its last
  block and keeps the first window.
- `mc_free` waits for all of its context's queued work before releasing
  anything, as libcuda does: `cuMemFree/in-flight` and both
  `cuMemFree/unrelated-busy/*` sections waited about 24 ms, the stream was
  idle after, and no section submitted GPU work. Another context's work is
  not waited for (`cuMemFree/other-ctx-busy/*`), as in libcuda.
- A managed piece's pages lose their advice first (`managed_reset`):
  read duplication, accessed-by for each visible GPU in ordinal order and
  then the CPU, the preferred location, as libcuda clears every processor it
  registered (`mem_managed_block`, both GPUs visible).

- With no context, `mc_free` frees in the pointer's owner, found with
  `mc__ptr_index_owner`, as libcuda frees with no current context
  (`memory/mem_states`). A NULL pointer is still `MC_OK` then; libcuda with no
  context was not measured on it.

## Beyond libcuda

None: nothing found for the free itself: the three calls are each needed,
and `UVM_FREE` already removes every GPU mapping. A block that stays live
for one small piece is the sub-allocator's cost; see `cuMemAlloc.md`'s page-
size note.

## Differences

- intended `cuMemFree/alloc-host` expects `CUDA_SUCCESS`: `mc_free` frees
  every kind of allocation libmc makes, host memory included, since libmc has
  no separate `cuMemFreeHost`.  libcuda refuses a `cuMemAllocHost` pointer with
  `CUDA_ERROR_INVALID_VALUE` (`mem_edges`, NVIDIA A2, 615.71.09).  The other
  refusals match: an unknown pointer, an interior one and a second free are
  `CUDA_ERROR_INVALID_VALUE` on both sides, and 0 is `CUDA_SUCCESS`.

- gap `cuMemFree/cuMemAlloc` (waits: module): libcuda frees the 4 KiB
  piece's 2 MiB block with it (`memory/mem_claims_alloc`); libmc's block also
  holds the copy kernel's code (2944 bytes, loaded at the twin's first
  device-to-device copy), so it stays (`copy/cuMemcpyDtoD.md`).
- gap `cuMemFree/alloc-no-implicit-sync` (waits: module): the same block.

- intended `cuMemFree/hostalloc` expects `CUDA_SUCCESS`: as
  `cuMemFree/alloc-host`, for a `cuMemHostAlloc` pointer
  (`memory/mem_claims_host`).
