---
functions: cuStreamQuery
family: stream
status: parity
probe: stream/stream_create
also: stream/wait, stream/blocking_order, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamQuery, sync/
hardware: any
---

# cuStreamQuery

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamQuery.md`.

## libmc design

`mc_stream_query` reads the semaphore of the stream's latest submission, then of each wait it
holds unsubmitted, then its prefetches. A stream holding only a wait on pending work is not ready,
as libcuda's (research `stream/wait`, `lone`). A point that will never retire reports the fault
from its channel's RM error notifier (`mc__channel_fault_status`); a fault poisons the whole
context, so every later call returns it. Zero driver calls. A blocking stream's query reads its own points only, as
libcuda's does (`sync/base/blk`, `sync/base/nb`: CUDA_SUCCESS in every round, with NULL work pending). A NULL stream with no context is
`MC_ECONTEXT` (libcuda's `CUDA_ERROR_INVALID_CONTEXT`, `stream/null_handles`); with the live context it is the default
stream, `CUDA_SUCCESS`.

## Beyond libcuda

- idea: Report faults per stream instead of per shared channel (see README,
  "Fault propagation").

## Differences

- intended `cuStreamQuery/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
