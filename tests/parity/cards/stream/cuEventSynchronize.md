---
functions: cuEventSynchronize
family: stream
status: parity
probe: stream/event
also: stream/stream_states, stream/null_handles, stream/dead_handles
sections: cuEventSynchronize
hardware: any
---

# cuEventSynchronize

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuEventSynchronize.md`.

## libmc design

A NULL event is `MC_EHANDLE` before any other check, before `mc_driver_init` as with a context, as libcuda's `CUDA_ERROR_INVALID_HANDLE` (`stream/stream_states`, `stream/null_handles`). A live event works with a NULL context: it names its own, as libcuda's with no current context (`stream/stream_states`, `no_ctx`).

`mc_event_synchronize` polls the semaphore of the recorded point and of each wait the event
carries: spin only. Add `CU_EVENT_BLOCKING_SYNC` parity with a futex wait on the channel's
semaphore, checked with the same CPU-time measurement used here. See README.md, "Channel pool".

## Beyond libcuda

- idea: A futex on the semaphore may avoid a dedicated OS event. Blocking
  waits free the CPU; that is parity, not a gain.

## Differences

- intended `cuEventSynchronize/state/pre_init_bogus` expects `not run`: a made-up handle before `mc_driver_init` is a
  caller error in libmc, as every dead handle (`mc_stream.h`); libcuda faults (`killed by SIGSEGV`,
  `stream/stream_states`), and the twin does not make the call.
- intended `cuEventSynchronize/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
- gap `cuEventSynchronize/blocking_sync/cpu`: libmc spins on a BLOCKING_SYNC event where libcuda's waiter yields
  (`yielded`: under half the wall time on the CPU, `stream/event`); the status is the same (`mc/stream/stream.c`,
  `mc_event_synchronize`).
