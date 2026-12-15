---
functions: cuStreamWaitEvent
family: stream
status: parity
probe: stream/wait
also: stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamWaitEvent
hardware: any
---

# cuStreamWaitEvent

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamWaitEvent.md`.

## libmc design

`mc_stream_wait_event` takes its context from the stream only: a NULL stream with no context is `MC_ECONTEXT`, as
libcuda's `cuStreamWaitEvent(NULL, ev)` with no current context (`stream/null_handles`), whatever the event's context.
A NULL event with a context is `MC_EHANDLE`, as libcuda's `CUDA_ERROR_INVALID_HANDLE` (`cuStreamWaitEvent/ctx/null_event`).
`mc_stream_wait_event` submits nothing. It records the event's point, and the waits the event
carries, on the stream; the stream's next submission opens with a semaphore acquire for each, as
libcuda's does (research `stream/wait`, `stream/pool_map`). An event recorded on the stream before
that submission carries the waits along. When more than `MC_STREAM_OWED` waits pile up, the ones
held so far are submitted first. See README.md, "Channel pool".

## Beyond libcuda

- idea: The event's semaphore dependency is per channel, so a wait on a
  shared channel also waits for every other stream's work queued on that
  channel before the event payload. Libmc can avoid this with a per-stream
  semaphore; see README.

## Differences

- intended `cuStreamWaitEvent/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
- gap `cuStreamWaitEvent/other_device_event`: libcuda's stream waits on an event of device 1's context
  (`CUDA_SUCCESS`, `stream/stream_claims`); libmc refuses an event of another context with MC_EINVAL: its acquire
  names a semaphore in the stream's own context.
- gap `cuStreamWaitEvent/wait_external`: `mc_stream_wait_event` takes no flags, so the twin cannot pass
  `CU_EVENT_WAIT_EXTERNAL`, which libcuda refuses outside a capture with `CUDA_ERROR_ILLEGAL_STATE`. Whether to add a
  flags argument (as the memory family's flags arguments) is a decision for the user.
