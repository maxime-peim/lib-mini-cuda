---
functions: cuMemAllocFromPoolAsync
family: memory
status: parity
probe: memory/mem_pool
sections: cuMemAllocFromPoolAsync/, cuMemFreeAsync/none, cuStreamSynchronize/created-pool-free
also: memory/mem_pool_track, memory/mem_pool_reuse, memory/mem_claims_pointer, memory/mem_states, memory/mem_claims_pool
hardware: any
---

# cuMemAllocFromPoolAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemAllocFromPoolAsync.md`.

## libmc design

`mc_malloc_from_pool_async(pool, n, stream)` in `mc/stream/pool.c`, which `mc_malloc_async` calls with the current pool. Chunks are allocated until the next would pass the pool's `max_size`, then the request is refused and they are freed, as libcuda does. `NULL` for an imported or destroyed pool.

## Beyond libcuda

None.

## Differences

- quirk: a request past `maxSize` allocates the chunk that still fits,
  then frees it.
- intended: once a pool cannot grow past `maxSize`, both reuse another
  stream's pending free under an internal dependency
  (`probes/memory/mem_pool_track`, `internal/`); libmc's wait is on the
  freeing channel's semaphore (`cuMemAllocAsync.md`).

- intended `cuMemAllocFromPoolAsync/no-ctx/default-stream` expects `CUDA_SUCCESS`:
  `mc_malloc_from_pool_async` takes a pool, which names its context, so there
  is no missing context to refuse; libcuda with no current context returns
  `CUDA_ERROR_INVALID_CONTEXT` (`memory/mem_claims_pointer`).
