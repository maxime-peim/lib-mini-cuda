---
functions: cuMemSetMemPool
family: memory
status: parity
probe: memory/mem_pool
sections: cuMemSetMemPool/, cuMemAllocAsync/current-own
also: memory/mem_states, memory/mem_claims_pool, memory/mem_pool_more
hardware: any
---

# cuMemSetMemPool

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemSetMemPool.md`.

## libmc design

`mc_mem_pool_set_current(ctx, pool)` in `mc/memory/pool/mempool.c`: `mc_malloc_async` takes from it. `MC_EINVAL` for a pool of another context, an imported one, or a destroyed one.

## Beyond libcuda

None.

## Differences

- gap `cuMemSetMemPool/mismatch/`: `mc_mem_pool_set_current` takes no
  location or type to mismatch.
- gap `cuMemSetMemPool/type/`: no allocation type argument.
- gap `cuMemSetMemPool/none-loc/`: no location argument, and no managed pools.
