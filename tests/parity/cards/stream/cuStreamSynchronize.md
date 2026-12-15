---
functions: cuStreamSynchronize
family: stream
status: parity
probe: stream/wait
also: stream/blocking_order, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamSynchronize, sync/
hardware: any
---

# cuStreamSynchronize

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamSynchronize.md`.

## libmc design

`mc_stream_synchronize` waits for the stream's latest submission, each wait it holds
unsubmitted, and its prefetches, polling each channel's semaphore (`mc__channel_wait`). Zero driver
calls, same as libcuda. A blocking stream's synchronize waits for its own work only, as libcuda's does
(`sync/base/blk`, `sync/base/nb` in `stream/blocking_order`). It also returns the memory pool's freed chunks, as libcuda's does. A NULL stream with no context is `MC_ECONTEXT`
(libcuda's `CUDA_ERROR_INVALID_CONTEXT`, `stream/null_handles`); with the live context it is the default stream. Whether
the poll spins or yields was not measured for libmc; add a CPU-time check if the poll changes.

## Beyond libcuda

None. A spinning wait burns a core; a sleep on the channel semaphore would free it at a latency cost. Make that a
per-stream flag only after measuring the latency.

## Differences

- intended `cuStreamSynchronize/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
- gap `cuStreamSynchronize/ctx_blocking_sync`: with the primary context's `CU_CTX_SCHED_BLOCKING_SYNC` set before it
  is active, libcuda's synchronize yields (`stream/stream_claims`); libmc keeps the flag
  (`mc_device_primary_ctx_set_flags`) but does not act on it and spins.
