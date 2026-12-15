---
functions: cuStreamAddCallback
family: stream
status: parity
probe: stream/host_func
also: stream/host_func_cb_order, stream/host_func_call, stream/host_func_refuse, stream/wait, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamAddCallback/, callback/, cb_order/, pair/, cuMemsetD32Async/cb_
hardware: any
---

# cuStreamAddCallback

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamAddCallback.md`.

## libmc design

A NULL context is libcuda's "no current context": a live stream names its own context and the call works, as libcuda's (`stream/stream_states`, `no_ctx`); the NULL stream names none, and the call is `MC_ECONTEXT`, as libcuda's `CUDA_ERROR_INVALID_CONTEXT` (`stream/null_handles`, `<fn>/no_ctx/null`).

`mc_stream_add_callback(ctx, stream, callback, user_data, flags)` (`mc/stream/hostfn.c`) queues the callback on
the same mechanism as `mc_launch_host_func` (see that card): the stream's release, the context's worker, and
the completion count that later work of the stream acquires. The worker passes the callback the stream, and
the status of its wait: `MC_OK`, or the fault of the channel the release went to. The stream it passes is the
handle the caller gave (NULL, `MC_STREAM_LEGACY`, `MC_STREAM_PER_THREAD` or the stream), not libmc's record for
it, so a per-thread record cannot be destroyed through the callback's argument.

- `flags` must be 0; a nonzero value and a NULL callback return `MC_EINVAL` with nothing queued, as libcuda
  does (`cuStreamAddCallback/flags_1`, `flags_1_runs`, `null_fn`).
- A NULL, legacy or per-thread stream: the NULL stream is accepted, as libcuda's is (the default stream).
- The callback runs on the context's worker, never on the caller, and shares its thread with the context's
  host functions; the process gains no thread for it (`pair/callback_thread_is_host_fn_thread`).
- Inside the callback the same calls are refused as inside a host function (`cuLaunchHostFunc.md`): allocation
  returns `MC_ENOT_PERMITTED`, and so does any wait for a count the worker has not produced, including a
  synchronize of the callback's own stream. libcuda's callback case is not probed, so this is the host-function
  rule applied to callbacks; unmeasured.

Unmeasured, chosen here (`mc/stream/hostfn.c`):

- The status passed after a context or device error: libcuda's is not produced (a sticky error needs a
  context reset, judged unsafe to repeat in a probe). libmc passes the fault of the channel the callback waited
  for, and skips a host function queued behind a faulted channel.
- The GPU-side wait that holds later work until the callback returns. libcuda's is not identified in its GPU
  trace (no acquire before the later memset), so the mechanism here (an acquire of the completion cell) is
  libmc's, not a copy of libcuda's.

## Differences

- intended `cuMemsetD32Async/cb_sentinel`: the sentinel is a `mc_stream_write_value32` on
  a host allocation, which maps libmc's 2 MiB semaphore block through UVM on first use (`wait.libcuda`'s
  `cuStreamWriteValue32/cell32` shows the same calls); libcuda's memset made none. See `cuLaunchHostFunc`.
- quirk: libcuda's contract says a call from a callback returns NOT_PERMITTED; measured, only the
  context-level call does (`cuCtxGetCurrent`). A stream query of its own stream returns NOT_READY and a memset
  of another stream returns SUCCESS (`host_func_call`). libmc follows the measured split.
- intended `cuStreamAddCallback/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
- intended `cuStreamAddCallback/sync_self` expects `CUDA_ERROR_NOT_PERMITTED`: a callback that synchronizes its
  own stream never returns in libcuda (killed by the 10 s alarm, `stream/stream_claims`, one case per process);
  libmc refuses it with MC_ENOT_PERMITTED, as for a host function (`host_fn/sync_self`, the chosen exceed).

## Beyond libcuda

None.
