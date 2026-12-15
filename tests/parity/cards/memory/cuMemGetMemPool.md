---
functions: cuMemGetMemPool
family: memory
status: parity
probe: memory/mem_pool
sections: cuMemGetMemPool/
also: memory/mem_states, memory/mem_claims_pool
hardware: any
---

# cuMemGetMemPool

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemGetMemPool.md`.

## libmc design

`mc_mem_pool_current(ctx)` in `mc/memory/pool/mempool.c`: the pool set, else the device's, made on first use.

## Beyond libcuda

None.

## Differences

- gap `cuMemGetMemPool/state/no_ctx`: libcuda answers for the location it is
  given, with no current context (`memory/mem_states`); `mc_mem_pool_current`
  keeps the current pool in a context, and with none returns `MC_ECONTEXT`.

- gap `cuMemGetMemPool/host/`: `mc_mem_pool_current` takes a context, not a
  location and type (`memory/mem_claims_pool`).
- gap `cuMemGetMemPool/other/`: the other location and type pairs.
- gap `cuMemGetMemPool/managed-none`: libmc has no managed pools.
