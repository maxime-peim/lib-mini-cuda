---
functions: cuEventQuery
family: stream
status: parity
probe: stream/event
also: stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuEventQuery
hardware: any
---

# cuEventQuery

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuEventQuery.md`.

## libmc design

A NULL event is `MC_EHANDLE` before any other check, before `mc_driver_init` as with a context, as libcuda's `CUDA_ERROR_INVALID_HANDLE` (`stream/stream_states`, `stream/null_handles`). A live event works with a NULL context: it names its own, as libcuda's with no current context (`stream/stream_states`, `no_ctx`).

`mc_event_query` checks the recorded point, then each wait the event carries, then the
prefetches queued before it. It returns `MC_ENOTREADY` while any is pending and the channel's fault
status for a point that will never retire. Zero driver calls, as libcuda. See README.md, "Channel
pool".

## Beyond libcuda

- idea: Per-event fault reporting; see README, "Fault propagation".

## Differences

- intended `cuEventQuery/state/pre_init_bogus` expects `not run`: a made-up handle before `mc_driver_init` is a
  caller error in libmc, as every dead handle (`mc_stream.h`); libcuda faults (`killed by SIGSEGV`,
  `stream/stream_states`), and the twin does not make the call.
- intended `cuEventQuery/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
