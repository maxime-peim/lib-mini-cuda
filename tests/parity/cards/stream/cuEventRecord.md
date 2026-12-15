---
functions: cuEventRecord, cuEventRecordWithFlags
family: stream
status: parity
probe: stream/event
also: stream/wait, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuEventRecord
hardware: any
---

# cuEventRecord

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuEventRecord.md`.

## libmc design

An event or a stream of another context is `MC_EHANDLE` from `mc_event_record` and `mc_event_record_with_flags`, as libcuda's `CUDA_ERROR_INVALID_HANDLE` (`stream/stream_claims`, `other_ctx_event`, `other_ctx_stream`); an undefined flag is `MC_EINVAL` (`flag_0x8`).

`mc_event_record` on a timed event submits the stream's waits and a timestamp (`mc__write_sem_timestamp`) in one submission, then the event's point, and carries no waits of its own; a DISABLE_TIMING event does no GPU work and takes the stream's point and the waits it still holds (libcuda-research stream/wait, lone). `mc_event_record_with_flags` accepts DEFAULT; EXTERNAL is MC_EILLEGAL_STATE outside a capture, as libcuda refuses it.

A NULL or `MC_STREAM_LEGACY` stream with no context is `MC_ECONTEXT` from `mc_event_record` and
`mc_event_record_with_flags`, as libcuda's `CUDA_ERROR_INVALID_CONTEXT` for `cuEventRecord` and `cuEventRecordWithFlags`
(`stream/null_handles`, `cuEventRecord/no_ctx/null`, `cuEventRecord/no_ctx/legacy`, `cuEventRecordWithFlags/no_ctx/null`).
The context comes from the stream only, as in `mc_stream_wait_event`. A NULL event with a context is `MC_EHANDLE`, as
libcuda's `CUDA_ERROR_INVALID_HANDLE` (`cuEventRecord/ctx/null_event`, `cuEventRecordWithFlags/ctx/null_event`).

## Beyond libcuda

None.

## Differences

- intended `cuEventRecord/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
- intended `cuEventRecordWithFlags/dead/` expects `not run`: as `cuEventRecord/dead/`.
