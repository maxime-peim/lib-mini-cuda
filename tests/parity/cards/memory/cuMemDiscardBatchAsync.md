---
functions: cuMemDiscardBatchAsync
family: memory
status: parity
probe: memory/mem_batch
sections: cuMemDiscardBatchAsync/, cuStreamQuery/after-busy-discard, readback/
also: memory/mem_claims_managed, memory/mem_states, memory/mem_discard_readback
hardware: any
---

# cuMemDiscardBatchAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemDiscardBatchAsync.md`.

## libmc design

`mc_mem_discard_batch(ctx, ptrs, sizes, count, stream)` in `mc/stream/prefetch.c`: a job of `UVM_DISCARD` (UNMAP) operations over the whole pages of each range, checked whole first. On an idle stream with no prefetch outstanding the caller makes them; otherwise the prefetch worker does, once the stream's work and prefetches have completed. The NULL and legacy streams are refused with `MC_EINVAL` and no call, as libcuda refuses them. The twin matches libcuda in every discard section but `unaligned`.

## Beyond libcuda

- done `cuStreamSynchronize/busy-discard`: `mc_stream_synchronize` and
  `mc_stream_query` wait for a deferred discard, so a host write after the
  synchronize cannot race it. libcuda's synchronize returns before its
  thread discards.
- done `tests/unit/mc_prefetch_test.c:test_discard`: A range covering no
  whole page makes no call, where libcuda passes UVM a wrapped length.

## Differences

- intended `cuMemDiscardBatchAsync/unaligned`: a range covering no whole
  page makes no call in libmc.
- quirk `cuMemDiscardBatchAsync/unaligned`: libcuda rounds the base up and
  passes UVM a wrapped length (`0xfffffffffffff000`), which UVM refuses;
  the call returns success.
- quirk: `cuStreamSynchronize` returns before libcuda's thread has made a
  deferred discard (66 to 117 us after, `busy/two`).
- intended: `mc_stream_synchronize` and `mc_stream_query` wait for a deferred
  discard.
- intended `cuMemDiscardBatchAsync/readback/after-discard` expects `0x5a 0x5a`:
  a consequence of the synchronize waiting for a deferred discard.  libcuda's
  first byte reads `0x01`, the twin's pre-fill touch: its `busy/two`
  discards of the same range are made by its thread after
  `cuStreamSynchronize/busy-discard` has returned, during the next block's
  fill, and drop the pages already written.  libmc's are made before
  `mc_stream_synchronize` returns.  On its own, libcuda reads back the fill
  after a discard (research `mem_discard_readback`).
