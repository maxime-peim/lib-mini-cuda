---
functions: cuMemPrefetchAsync
family: memory
status: parity
probe: memory/mem_prefetch
also: memory/mem_batch, memory/mem_prefetch_race, memory/mem_prefetch_cell, module/fault_prefetch, memory/mem_claims_managed, memory/mem_states, memory/mem_managed
sections: cuMemPrefetchAsync/, cuStreamQuery/after-busy-prefetch, cuEventQuery/after-prefetch
hardware: any
---

# cuMemPrefetchAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPrefetchAsync.md`.

## libmc design

`mc_mem_prefetch(ctx, ptr, n, location, stream)` in `mc/stream/prefetch.c`. The pool is a block of kind `MC_BLOCK_SEMA_POOL` made by `mc_init`, as libcuda makes its pool with the context, in libcuda's order, in a managed window; if that fails, the first prefetch retries. Each stream gets a cell and a payload. On an idle stream (its current channel has retired its last submission and none of its prefetches is queued) the caller makes `UVM_MIGRATE`. Otherwise the prefetch is queued for a worker thread, started with the first such prefetch, which waits for the stream's channel semaphore to reach the payload of its last submission and then makes the call, in queue order. `mc_stream_synchronize` and `mc_stream_query` also wait for or read the stream's cell. A refused migration is logged and its payload written by the CPU, so the stream does not wait for it.

The twin `mem_prefetch.mc.c` matches libcuda in all 22 sections. Pinned to node 1, every `cpuNumaNode` matches.

- An event recorded after a prefetch waits for the migration, as libcuda's does.
- One queue serves every stream, as libcuda's single thread does.
- `cuStreamWaitEvent` on such an event does not wait for the migration: UVM orders
  access to pages in flight.

## Beyond libcuda

- done `cuMemPrefetchAsync/busy/host`: libmc's channels already count their
  submissions, so the worker waits on the stream's own semaphore and the
  busy stream gets no extra methods where libcuda queues 11.

## Differences

- quirk: UVM refuses the migration of a pointer libcuda does not know, and
  the call still returns success.
- quirk: a device-7 location returns `CUDA_ERROR_INVALID_DEVICE` (101) where
  every other refusal returns `CUDA_ERROR_INVALID_VALUE` (1).
- quirk: for the host and the current NUMA node, libcuda passes UVM the
  calling thread's NUMA node, not the GPU's.
- intended: on a busy stream libmc's worker waits on the stream's own
  channel semaphore, where libcuda queues 11 methods (a semaphore acquire
  and a report) on the stream for its thread to wait on.
- intended: libmc makes its semaphore pool in `mc_init`; libcuda makes its
  pool with the context, outside any section.
