# Memory family

libcuda's side of this family (what libcuda does, measured) is libcuda-research's `cards/memory/README.md`.

## Proposed libmc architecture

Two tiers, as in `mc` today: `mcl` makes one driver call per function and
keeps no state; `mc` keeps the state and makes the calls libcuda would.

- **mcl (driver calls, no state).** Already has `mcl_rm_alloc`,
  `mcl_rm_control`, `mcl_rm_alloc_memory`, `mcl_rm_map_memory`,
  `mcl_uvm_map_external` and `mcl_uvm_unmap_external` (`mc/include/mc/mcl.h`).
  Add thin wrappers for the UVM requests the family needs, each over
  `mcl_ioctl` (`mcl.h:62`): `UVM_VALIDATE_VA_RANGE`, `UVM_DISABLE_READ_DUPLICATION`,
  `UVM_ENABLE_READ_DUPLICATION`, `UVM_SET_PREFERRED_LOCATION`,
  `UVM_SET_ACCESSED_BY`, the `UNSET_` forms, `UVM_MIGRATE`, `UVM_DISCARD`,
  `UVM_FREE` (`mc/driver/uvm.c`).
- **mc (state and libcuda's behaviour).** Four pieces, in this order.

1. **Address allocator over reserved CPU windows** (`mc/gpu/vaspace.c`). Reserve
   the 512 MiB window at 1 TiB at context creation, as libcuda does, so GPU VA
   equals CPU VA (Paper F1). When it fills, reserve the next window with the
   same trim (window + 512 MiB - 4 KiB, cut by 256 MiB at each end). Freed
   ranges go to a free list. Managed ranges and pools take their own windows
   from the same allocator; the 1 TiB window is for device and pinned host.
2. **Block sub-allocator** (`mc/memory/alloc.c`, new `mc/memory/block.c`). 2 MiB
   blocks, bump allocation with reuse of holes, a live-piece count per block.
   Device and pinned host share it, as libcuda does. The write-combined path
   does not (see the host cards).
3. **Range table** (`mc/context/context.h`, replacing the 256-slot
   `MC_ALLOC_TABLE_SLOTS` array of `mc/memory/alloc.c:43`). Ordered by address,
   growable, one entry per allocation and per managed range, with the advice
   state and the last prefetch location. Pointer attributes, range attributes,
   `mc_gpu_va` and `mc_memcpy`'s lookup read it. Replacing the flat scan is
   the first item below because every other item uses it.
4. **Host and managed paths.** The host path (`mc_malloc_host`,
   `mc_malloc_host_wc`, `mc_host_register`) moves to the OS-descriptor class
   and loses the per-call `REGISTER_FD`. The managed path (new
   `mc_malloc_managed`) and the pool path (new `mc_malloc_async`,
   `mc_pool_*`) sit on the range table and the UVM wrappers.

## Ordered implementation plan

Each step ends with `parity diff` against the probe twins
(`probes/memory/*.mc.c`), and with the host gates in `CLAUDE.md`.

1. **Range table.** Replace the 256-slot array with an ordered, growable table.
   Behaviour unchanged; `mc_gpu_va` and `mc_free` read it. Covers the lookup
   used by `cuMemHostGetDevicePointer`, `cuPointerGetAttribute` and
   `cuMemGetAddressRange`. Test: `tests/unit/` for lookup with 10 000 entries.
2. **Address allocator and the second window.** Reserve the 1 TiB window at
   context creation; add window growth. Test: `mem_block` window section, with
   libmc placing blocks in the window and its window-edge section matching.
3. **Block sub-allocator for device memory.** `mc_malloc_device` on 2 MiB
   blocks; `mc_free` returns a block when its count is zero. Test: `mem_block`
   and `mem_alloc` diffs show the same 0-call sections as libcuda.
4. **Pinned host.** OS-descriptor class, sub-allocation for default and
   DEVICEMAP requests, WC on its own object, `mc_host_flags` reporting DEVICEMAP.
   Test: `mem_host` diff.
5. **Pointer and range queries.** `mc_pointer_attr`, `mc_range`, `mc_range_attr`,
   `mc_pointer_set_attr` (`SYNC_MEMOPS` made real in `mc_memcpy`). Test:
   `mem_pointer` and `mem_alloc` (`cuMemGetAddressRange`).
6. **Managed memory.** `mc_malloc_managed` on the managed window, validate and
   read-duplication through the UVM wrappers, advice and range attributes from
   the table. Test: `mem_managed` diff (twin: `twins/memory/mem_managed.c`).
7. **Prefetch, discard, batch.** `mc_prefetch`, `mc_discard` as stream entries;
   the batch forms loop over them. Test: `mem_managed` and `mem_discard_readback`.
8. **Pools.** `mc_malloc_async`, `mc_free_async`, the pool object with its
   reservation, attributes, trim (which must release, unlike libcuda's
   observed no-op), access. Test: `mem_pool` diff.
9. **Pool sharing.** Export and import of the fd and the pointer. Needs a fork
   test; add it before claiming parity.
10. **Beyond libcuda.** Pitch without padding; per-block write-combined size;
    sub-range advice and migrate tiling; placing managed in the 1 TiB window.
    Each is measured against libcuda first, then shipped under a flag.
