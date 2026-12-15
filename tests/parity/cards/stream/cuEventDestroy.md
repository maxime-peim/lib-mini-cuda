---
functions: cuEventDestroy
family: stream
status: parity
probe: stream/event
also: stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuEventDestroy
hardware: any
---

# cuEventDestroy

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuEventDestroy.md`.

## libmc design

A NULL event is `MC_EHANDLE` before any other check, before `mc_driver_init` as with a context, as libcuda's `CUDA_ERROR_INVALID_HANDLE` (`stream/stream_states`, `stream/null_handles`). A live event works with a NULL context: it names its own, as libcuda's with no current context (`stream/stream_states`, `no_ctx`).

`mc_event_destroy` frees the host record. Zero driver calls, as libcuda. A timed event's timing slot is held until
every record that writes it has retired: its latest record, and the earlier ones still pending on other channels
(`mc_event_record` keeps them, up to `MC_EVENT_OLDER`; `stream/timing.c`). The slot is reused only after the last of
them retires. libcuda's slot reuse is not measured, so this is libmc's own rule.

## Beyond libcuda

None.

## Differences

- intended `cuEventDestroy/state/pre_init_bogus` expects `not run`: a made-up handle before `mc_driver_init` is a
  caller error in libmc, as every dead handle (`mc_stream.h`); libcuda faults (`killed by SIGSEGV`,
  `stream/stream_states`), and the twin does not make the call.
- intended `cuEventDestroy/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
