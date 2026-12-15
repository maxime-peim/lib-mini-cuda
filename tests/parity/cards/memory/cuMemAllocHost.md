---
functions: cuMemAllocHost
family: memory
status: parity
probe: memory/mem_host
also: memory/mem_host_peer, memory/mem_states, memory/mem_claims_alloc
sections: cuMemAllocHost/
hardware: any
---

# cuMemAllocHost

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemAllocHost.md`.

## libmc design

`mc_malloc_host(ctx, n)` places a piece of a host block with the device sub-allocator (`mc__block_alloc` with `host` set, `mc/memory/block.c`). A new host block backs its window slots with shared anonymous pages (`mc__va_window_back`), describes them to RM with `mc__rm_alloc_os_descriptor` (the OS-descriptor class, on the context's GPU fd, cached) and maps them with UVM. The last piece's free makes `UVM_FREE`, `RM_FREE` and returns the slots to `PROT_NONE`. `mem_host` and `mem_host_block` match libcuda's calls section by section; libmc's addresses sit `0x7c00000` lower, because libmc does not yet put its context's own buffers at the start of the first window (the context family).

`mc_host_register` uses the same OS-descriptor call, which also gave it libcuda's `COHERENCY=CACHED` (libmc had asked for `WRITE_BACK`) and dropped its per-call `REGISTER_FD`. `mc_malloc_host_wc` keeps an object of its own, see `cuMemHostAlloc.md`.

Pinned host memory is the process's, as libcuda's: every UVM range of host memory, a host block's, a write-combined block's or a registration's, is recorded process-wide (`mc__host_share`, `mc/gpu/host_share.c`) and, for each other GPU with a context, duplicated into that GPU's device (`RM_DUP_OBJECT`) and mapped for it under the original handle. A GPU's first context maps the ranges already there and its last unmaps them; a range's release unmaps it from the other GPUs and frees their duplicates before its own `UVM_FREE` (`mc__host_unshare`). libmc's own buffers (pushbuffers, semaphores) are not shared: libcuda's retain also maps the new context's internal system memory for GPU0, which libmc's contexts keep to themselves.

Parity on 615.71.09, NVIDIA A2 as ordinal 0 with two GPUs visible, `parity check memory/mem_host_peer`: every allocation and free section matches libcuda's calls, the two-context ones with their dup and second map, and all 10 results match. The second context's creation and release differ as a whole (the context family); within them libmc dups and maps the existing host block for GPU1, and unmaps it and frees the duplicate at the release.

## Beyond libcuda

- idea: libcuda's 2 MiB rounding costs 2 MiB of pinned memory for a 4 KiB
  request, but only once per block. Pinned memory is scarcer than device
  memory on most systems (it is not swappable), and the driver allows the
  OS-descriptor wrap at any page-aligned size, so a block sized to the
  request would pin less for a process making one small allocation. libmc
  does not do this: it would change the placement the parity diff compares.

## Differences

