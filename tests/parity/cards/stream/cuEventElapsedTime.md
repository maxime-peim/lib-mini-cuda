---
functions: cuEventElapsedTime
family: stream
status: parity
probe: stream/event
also: stream/stream_states, stream/dead_handles
sections: cuEventElapsedTime
hardware: any
---

# cuEventElapsedTime

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuEventElapsedTime.md`.

## libmc design

A NULL event is `MC_EHANDLE` before any other check, before `mc_driver_init` as with a context, as libcuda's `CUDA_ERROR_INVALID_HANDLE` (`stream/stream_states`, `stream/null_handles`). A live event works with a NULL context: it names its own, as libcuda's with no current context (`stream/stream_states`, `no_ctx`).

`mc_event_elapsed_time` checks, in libcuda's order: a null output is MC_EINVAL; a null event, one never recorded, or one with DISABLE_TIMING is MC_EHANDLE; an event not complete is MC_ENOTREADY; else the difference of the two timestamps in ms (read at the slot's +8). A null `end` is MC_EHANDLE, as libcuda's (measured: `cuEventElapsedTime/null_end`).

The difference is signed: an `end` recorded before `start` gives a negative time. libcuda's value for that case is not
measured, so no section compares it; the unit test (`mc_stream_order_test`, `test_timing`) pins libmc's own sign.

## Beyond libcuda

None.

## Differences

- intended `cuEventElapsedTime/state/pre_init_bogus` expects `not run`: a made-up handle before `mc_driver_init` is a
  caller error in libmc, as every dead handle (`mc_stream.h`); libcuda faults (`killed by SIGSEGV`,
  `stream/stream_states`), and the twin does not make the call.
- intended `cuEventElapsedTime/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
