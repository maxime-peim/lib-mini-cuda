---
functions: cuMemPoolTrimTo
family: memory
status: parity
probe: memory/mem_pool_reuse
sections: cuMemPoolTrimTo/
also: memory/mem_states, memory/mem_claims_pool
hardware: any
---

# cuMemPoolTrimTo

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolTrimTo.md`.

## libmc design

`mc_mem_pool_trim_to(pool, keep)` in `mc/memory/pool/mempool.c`: chunks go from the end while they hold no pending free and the pool keeps at least `keep`. The twin matches libcuda in both sections, and in `mem_pool_track`'s `retire/` cases.

## Beyond libcuda

None: nothing.

## Differences

None known.
