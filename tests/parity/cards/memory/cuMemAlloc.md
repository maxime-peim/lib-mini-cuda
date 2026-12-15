---
functions: cuMemAlloc
family: memory
status: parity
probe: memory/mem_alloc
sections: cuMemAlloc/
also: memory/mem_block, memory/mem_window_trim, memory/mem_states, memory/mem_claims_alloc
hardware: any
---

# cuMemAlloc

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemAlloc.md`.

## libmc design

libmc matches every measured behaviour (`mc/memory/block.c`):
`parity diff memory/mem_block` reports every section the same but the
window openings listed below, and the twin's printed offsets in a block
equal libcuda's.

- `mc__device_p2p_init` (`mc/memory/alloc.c`) creates the P2P object under
  the context's subdevice as `TYPE_BAR1`, and as `TYPE_NVLINK` if RM refuses
  BAR1, then registers the UVM VA space. With neither, allocations stay
  unregistered and usable.
- `mc__block_alloc` carves requests of up to 2 MiB in 512-byte units, first
  fit with splitting, and gives larger requests a block of their own rounded
  to 2 MiB. A block registers, then maps, as libcuda does.
- A device block is asked as libcuda asks it, `PHYSICALITY=ALLOW_NONCONTIGUOUS`
  with no `attr2` (`mc__rm_alloc_device_block`), and RM picks contiguous or
  scattered huge pages, so the attributes RM writes back are libcuda's at
  every size and a request near the free memory succeeds on a fragmented
  device as libcuda's does (`memory/mem_alloc_large`).
- `mc__uvm_pageable_mem_access` asks `UVM_PAGEABLE_MEM_ACCESS` after UVM
  setup, and the windows follow libcuda's table above: the first at 1 TiB,
  later ones kernel-placed with libcuda's over-reserve and trim, aligned to
  the granule, and released with their last block. Under gVisor libmc's
  windows open as libcuda's do: a 64 MiB first window, then
  `64 MiB - 4 KiB` reservations trimmed to 32 MiB.
- The allocation table records the size asked for.

Differences left, each outside this card:

- libmc's first window starts empty, because libmc's own buffers are not in
  it, so it holds 256 blocks to libcuda's 194 natively, and 32 to libcuda's
  2 (in its third window) under gVisor. The fill's window openings are
  therefore at other indices (`cuMemAlloc/2MiB/fill/*`, three sections
  natively, five under gVisor). libcuda's first 124 MiB holds 18 of its
  own buffers and the dynamic-parallelism region; libmc maps 3 buffers at
  context creation, at `0x208xxxxxx`, and has no counterpart for most of
  libcuda's. This closes with the context work (`cuDevicePrimaryCtx.md`),
  once each of those buffers is explained and libmc creates its own.
- libmc creates the P2P object only for its context's GPU; libcuda creates
  one per GPU. A libmc context is one GPU, so nothing it allocates is missed.
- libmc's VA space lacks `ENABLE_PAGE_FAULTING`. Device memory does not
  fault; managed memory does (`cuMemAllocManaged.md`).
- `cuMemGetAddressRange` and `cuPointerGetAttribute` have no libmc
  counterpart yet (`mem_alloc`'s two remaining sections).

## Beyond libcuda

- idea: **Sub-range mapping.** `UVM_MAP_EXTERNAL_ALLOCATION` takes an
  offset, so libmc can map part of an allocation, or one allocation at
  several addresses.
- idea: **Page size by request.** libcuda uses 2 MiB pages for every
  request. `NVOS32_ATTR_PAGE_SIZE` allows 64 KiB pages, which waste less for
  small long-lived buffers that defeat the sub-allocator. Not implemented.
- idea: **Registration by sub-range.** `REGISTER_VIDMEM` takes 64
  KiB-aligned sub-ranges, so an allocation could be exposed to RDMA in part.
  libcuda registers whole objects. Not implemented.

## Differences

- timing `cuMemAlloc/2MiB/fill/194`: the fill's second window opens here,
  and which trims its reservation gets depends on where the kernel places
  it. libmc's sometimes lands one page above a 512 MiB boundary and needs no
  tail trim, where libcuda's captured run needed both. Given the same
  placement both make the same trims, and neither unmaps zero bytes
  (`memory/mem_window_trim`, results equal).

- gap `cuMemAlloc/out-of-memory`: after RM refuses a block, libcuda unmaps
  its window, releases the device pools' free chunks and asks again in a new
  window (research `memory/mem_alloc_large`); libmc asks once.
