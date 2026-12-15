---
functions: cuMemPoolGetAttribute
family: memory
status: parity
probe: memory/mem_pool_reuse
sections: cuMemPoolGetAttribute/
also: memory/mem_pool, memory/mem_states, memory/mem_claims_pool
hardware: any
---

# cuMemPoolGetAttribute

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolGetAttribute.md`.

## libmc design

`mc_mem_pool_get_attribute(pool, attr, value)` in `mc/memory/pool/mempool.c`, numbered as `CUmemPool_attribute`; the reuse and identity attributes are `int`, the others `uint64_t`. The twin reads every value libcuda reads, at every point of the probe. The identity attributes are read-only: a pinned pool on the context's device; an imported pool reports its range as MAX_POOL_SIZE.

## Beyond libcuda

None: nothing.

## Differences

