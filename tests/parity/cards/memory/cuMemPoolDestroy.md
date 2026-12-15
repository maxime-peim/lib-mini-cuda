---
functions: cuMemPoolDestroy
family: memory
status: parity
probe: memory/mem_pool
sections: cuMemPoolDestroy/, cuStreamSynchronize/destroyed-pool-free
also: memory/mem_states, memory/mem_claims_pool, memory/mem_pool_more
hardware: any
---

# cuMemPoolDestroy

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolDestroy.md`.

## libmc design

`mc_mem_pool_destroy(pool)` in `mc/stream/pool.c`: releases the free chunks and, when none is left, the range and its share of the reservation. A pool still in use is marked and goes at the synchronize that releases its last chunk. `MC_EINVAL` for the device's pool, as `cuda.h` says; the current pool falls back to the device's.

## Beyond libcuda

None.

## Differences

- gap `cuMemPoolDestroy/managed-none/`: libmc has no managed pools
  (`memory/mem_claims_pool`).
