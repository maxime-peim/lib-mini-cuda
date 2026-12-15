---
functions: cuMemFreeAsync
family: memory
status: parity
probe: memory/mem_pool_reuse
also: memory/mem_free_destroy, memory/mem_claims_pointer, memory/mem_states, memory/mem_claims_pool
sections: cuMemFreeAsync/, cuMemFree/async-pointer, pool/, pool-running/, alloc/, running/, alive/
hardware: any
---

# cuMemFreeAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemFreeAsync.md`.

## libmc design

`mc_free_async(ctx, p, stream)` in `mc/stream/pool.c`: the piece's units become pending, tagged with the stream and its channel's last submission, and the stream's marker count goes up. `mc_stream_synchronize` frees the pending pieces of the stream it synchronized only. Another allocation's pointer is kept until a synchronize of its own stream, then released as `mc_free` releases it. `mc_stream_destroy` releases the stream's frees that have run, chunks included, and leaves the rest with no stream: each counts once it has run, at the next synchronize of any stream (research `memory/mem_free_destroy`). `mc_free` of a pool pointer frees it at once and releases what the threshold allows. The twin matches libcuda in every free section.

## Beyond libcuda

- done `cuMemFree/async-pointer/end`: `mc_free` of a pool pointer takes
  its bytes off `USED_MEM_CURRENT`, where libcuda's count keeps them.
- done `tests/unit/mc_mempool_test.c:test_destroy_frees`: A
  `mc_malloc_device` pointer given to `mc_free_async` on a stream destroyed
  before a synchronize of it is freed once the free has run: at the destroy,
  or at the next synchronize. libcuda never frees it (`mem_free_destroy`,
  `alloc/`, `running/`: no call through `cuCtxSynchronize`); the user chose
  to free it. No section shows the difference on the A2: libmc's frees there
  make no call, since the copy kernel's code keeps the block live (below).

## Differences

- quirk: `cuMemFree` of a pool pointer frees it, but the pool's
  `USED_MEM_CURRENT` keeps counting its bytes.
- intended `cuMemFree/async-pointer/end` expects `reserved 0 (high 134217728) used 0 (high 107020292)`:
  libmc's `mc_free` of a pool pointer takes its bytes off `USED_MEM_CURRENT`.
- quirk: a `cuMemAlloc` pointer given to `cuMemFreeAsync` is freed only at
  a synchronize of the stream it was freed on, and never once that stream is
  destroyed first (`mem_free_destroy`).
- timing `pool-running/sync-other`: a pool block whose free was still running
  when its stream was destroyed. libcuda's worker thread releases the chunk
  once the free has run, outside any call; libmc has no such thread and
  releases it at the next synchronize (the user's choice).
- gap `alive/sync-own` (waits: module): libcuda frees the pointer's 2 MiB block here
  (`RM_CONTROL`, `UVM_FREE`, `RM_FREE`); in libmc the block also holds the
  copy kernel's code, loaded at the probe's first device-to-device copy, so
  it stays (`copy/cuMemcpyDtoD.md`, `cuMemcpyDtoD/device/4KiB/first`). Closes
  with the module family's code heap.
