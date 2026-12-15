---
functions: cuStreamDestroy
family: stream
status: parity
probe: stream/stream_create
also: stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamDestroy
hardware: any
---

# cuStreamDestroy

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamDestroy.md`.

## libmc design

`mc_stream_destroy` frees the host record without waiting for the stream's work, as libcuda's destroy
(research `memory/mem_free_destroy`). It makes no driver call of its own: the stream's channels belong to the
context's pool and stay open for other streams (research `stream/pool_map`). Its frees that have run are released
then, chunks included; the rest are released once they have run, at the next synchronize, where libcuda's worker
thread releases them (`memory/cuMemFreeAsync.md`). A wait the stream still holds unsubmitted is dropped with it.

`mc_stream_destroy(NULL)` is `MC_EHANDLE` before any other check, with or without a context and before
`mc_driver_init`, as libcuda's `CUDA_ERROR_INVALID_HANDLE` (`stream/stream_states`, `stream/null_handles`).
`MC_STREAM_LEGACY` and `MC_STREAM_PER_THREAD` are `MC_EHANDLE` with a context and `MC_ECONTEXT` without one, as
libcuda's (`cuStreamDestroy/ctx/legacy`, `/pt`, `/no_ctx/legacy`, `/no_ctx/pt`). A live stream is destroyed with a NULL
context: the stream names its own, as libcuda's `cuStreamDestroy/state/no_ctx`.

## Beyond libcuda

None: destroy does not need to free the pool blocks; libcuda does not
either.

## Differences

- intended `cuStreamDestroy/state/pre_init_bogus` expects `not run`: a made-up handle before `mc_driver_init` is a
  caller error in libmc, as every dead handle (`mc_stream.h`); libcuda faults (`killed by SIGSEGV`,
  `stream/stream_states`), and the twin does not make the call.
- intended `cuStreamDestroy/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
