---
functions: cuMemPrefetchBatchAsync
family: memory
status: parity
probe: memory/mem_batch
sections: cuMemPrefetchBatchAsync/
also: memory/mem_claims_managed, memory/mem_states, memory/mem_managed, memory/mem_discard_readback
hardware: any
---

# cuMemPrefetchBatchAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPrefetchBatchAsync.md`.

## libmc design

`mc_mem_prefetch_batch(ctx, ptrs, sizes, count, locations, location_starts, location_count, stream)` in `mc/stream/prefetch.c`. A batch is one job of operations, checked whole before any is made, run by the caller on an idle stream and by the prefetch worker on a busy one; `mc_mem_prefetch` is a batch of one. The NULL and legacy streams are refused with `MC_EINVAL` and no call, as libcuda refuses them; the per-thread stream is accepted. The twin `mem_batch.c` matches libcuda in every prefetch-batch section.

- A later location starting before an earlier one is refused, as the documentation
  says the starts increase.

## Beyond libcuda

None.
## Differences

- quirk: location starts that repeat (`{0, 0}`) are accepted, though
  documented as increasing; the later location wins.
