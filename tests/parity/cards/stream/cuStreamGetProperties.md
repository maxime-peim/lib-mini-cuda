---
functions: cuStreamGetFlags, cuStreamGetPriority, cuStreamGetId, cuStreamGetDevice, cuStreamGetCtx
family: stream
status: parity
probe: stream/stream_create
also: stream/priority_clamp, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamGetFlags, cuStreamGetPriority, cuStreamGetId, cuStreamGetDevice, cuStreamGetCtx
hardware: any
---

# cuStreamGetProperties

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamGetProperties.md`.

## libmc design

The five queries (`mc/stream/stream.c`: `mc_stream_get_flags`, `mc_stream_get_priority`, `mc_stream_get_id`,
`mc_stream_get_device`, `mc_stream_get_ctx`) read the stream record and make no driver call, as libcuda's.
`mc_stream_get_device` returns the context's CUDA ordinal (`mc_ctx_t.ordinal`); `mc_stream_get_ctx` returns the
stream's context. A NULL stream names the default stream, `MC_STREAM_LEGACY` the same stream, and
`MC_STREAM_PER_THREAD` the calling thread's own stream on the context (`mc__stream_resolve`); a stream of another
context, or a NULL output pointer, is `MC_EINVAL`, which libcuda also returns for a NULL output: research's `priority_clamp` measures each `null_*_out` case
in its own process (`CUDA_ERROR_INVALID_VALUE`); the export holds each result, and the twin runs them in the same process,
so the check compares them (`mc_stream_order_test` asserts the refusal too). The legacy and per-thread answers match libcuda's (flags 0, priority 0, device 0, the current
context) in `priority_clamp`.

With no context, a NULL, `MC_STREAM_LEGACY` or `MC_STREAM_PER_THREAD` stream is `MC_ECONTEXT` from every getter, as libcuda's
`CUDA_ERROR_INVALID_CONTEXT` for the same calls with no current context (`stream/null_handles`); a live stream answers with
a NULL context, as libcuda's with none current (`stream/stream_states`, `no_ctx`).

The ids come from one process-wide counter (`mc__stream_next_id`, `mc/stream/props.c`), which libmc's default
stream takes first. libcuda's counter also numbers the streams it makes for itself (see Differences).

## Beyond libcuda

None.

## Differences

- intended `cuStreamGetId/null` expects `CUDA_SUCCESS id 1`: libmc numbers its own streams from 1 in a process; libcuda's
  counter also takes the streams it makes for itself, so its NULL stream is 7 in the research trace (libcuda-research
  `cards/stream/cuStreamGetProperties.md`, open question, settled). Reproducing those numbers would mean modelling libcuda's
  internal streams, which libmc does not have.
- intended `cuStreamGetId/legacy` expects `CUDA_SUCCESS id 1`: `CU_STREAM_LEGACY` is the NULL stream, so libmc gives it the
  NULL stream's id (libmc's counter, as above); libcuda answers 7, the NULL stream's id in its process.
- intended `cuStreamGetId/per_thread` expects `CUDA_SUCCESS id 6`: the per-thread stream takes libmc's next id at its
  first use (in `priority_clamp`, after the two streams created before it); libcuda answers 18 in its process, from its
  own counter.
- intended `cuStreamGetId/first` expects `2`: the first created stream takes libmc's id after its default stream's
  (1); libcuda answers 14 in `stream_create`, from its own counter (see `cuStreamGetId/null`).
- intended `cuStreamGetFlags/destroyed` expects `not run`: a freed handle is a caller error in libmc (`mc_stream.h`);
  libcuda crashes (`killed by SIGSEGV` in the export), and the twin does not run the call.
- intended `cuStreamGetPriority/destroyed` expects `not run`: the same as `cuStreamGetFlags/destroyed`.
- intended `cuStreamGetId/destroyed` expects `not run`: the same as `cuStreamGetFlags/destroyed`.
- intended `cuStreamGetCtx/destroyed` expects `not run`: the same as `cuStreamGetFlags/destroyed`.
- quirk: a destroyed stream handle crashes libcuda (SIGSEGV) in four queries, `cuStreamGetFlags`, `cuStreamGetPriority`,
  `cuStreamGetId` and `cuStreamGetCtx` (libcuda-research `probes/stream/priority_clamp.c`, one case per process).
  `cuStreamGetDevice` faults too, and every getter on a made-up handle (`stream/dead_handles`). libmc does not check a
  freed handle either:
  it is a caller error, documented in `mc_stream.h` (the user's decision, 2026-12-14; a registry would cost a lookup in
  every stream call).
- intended `cuStreamGetFlags/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
- intended `cuStreamGetPriority/dead/` expects `not run`: as `cuStreamGetFlags/dead/`.
- intended `cuStreamGetId/dead/` expects `not run`: as `cuStreamGetFlags/dead/`.
- intended `cuStreamGetDevice/dead/` expects `not run`: as `cuStreamGetFlags/dead/`.
- intended `cuStreamGetCtx/dead/` expects `not run`: as `cuStreamGetFlags/dead/`.
