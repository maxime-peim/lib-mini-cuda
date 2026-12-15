---
functions: cuMemDiscardAndPrefetchBatchAsync
family: memory
status: parity
probe: memory/mem_batch
sections: cuMemDiscardAndPrefetchBatchAsync/
also: memory/mem_claims_managed, memory/mem_states, memory/mem_managed
hardware: any
---

# cuMemDiscardAndPrefetchBatchAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemDiscardAndPrefetchBatchAsync.md`.

## libmc design

`mc_mem_discard_and_prefetch_batch(...)` in `mc/stream/prefetch.c`: one job with the discards (no flags) then the migrations, ordered as a discard is (after the stream's prefetches). The NULL and legacy streams are refused with `MC_EINVAL` and no call, as libcuda refuses them (`memory/mem_claims_managed`, `memory/mem_batch`). The twin matches libcuda in every section.

## Beyond libcuda

None.

## Differences

