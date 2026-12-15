---
functions: cuLaunchHostFunc
family: stream
status: parity
probe: stream/host_func
also: stream/host_func_call, stream/host_func_refuse, stream/host_func_sync, stream/host_func_threads, stream/host_func_cb_order, stream/wait, stream/null_handles, stream/stream_states, stream/dead_handles, stream/stream_claims
sections: cuLaunchHostFunc/, host_fn/, order/, threads/, streams/, cuMemsetD32Async/order
hardware: any
---

# cuLaunchHostFunc

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuLaunchHostFunc.md`.

## libmc design

A NULL context is libcuda's "no current context": a live stream names its own context and the call works, as libcuda's (`stream/stream_states`, `no_ctx`); the NULL stream names none, and the call is `MC_ECONTEXT`, as libcuda's `CUDA_ERROR_INVALID_CONTEXT` (`stream/null_handles`, `<fn>/no_ctx/null`).

`mc_launch_host_func(ctx, stream, fn, user_data)` (`mc/stream/hostfn.c`) queues the function in the stream
with no driver call:

- The stream's position is a release on its latest channel (`mc__stream_release`), after everything
  queued on the stream. The worker waits for that point, so the function runs after the work before it.
- The stream's next submission, of any kind, acquires the context's completion cell for that count
  (`mc__stream_begin_bytes`), so later work waits for the function to return. Queries, synchronizes and
  events of the stream wait for the same count.
- Each context has one worker thread, made at its first launch and joined by the context teardown. The
  worker takes the functions in launch order, whichever stream they are in, so the functions of one
  context never overlap and two contexts' functions run on two threads. The completion cell is a UVM
  semaphore cell from the prefetch pool (`mc__prefetch_take_cell`), written with the count after each
  function returns.
- Inside a function, the worker sets a thread-local flag keyed to its context (`mc__ctx_on_worker(ctx)`), so a
  function may use another context. These calls return `MC_ENOT_PERMITTED` there, as libcuda's do
  (`host_fn/call_memalloc`, `call_memalloc_async`, `call_host_register`, `call_free_pre`, measured on the A2):
  `mc_malloc_device`, `mc_malloc_pitch`, `mc_malloc_host`, `mc_malloc_host_wc`, `mc_malloc_managed`,
  `mc_malloc_async`, `mc_host_register`, and `mc_free` of non-pool memory (libcuda refuses `cuMemFree` even of a
  pointer allocated before the launch). A query of the function's own stream is not ready, as libcuda's is,
  because the count it waits for is not reached until the function returns.
- Also refused from a function, because the wait could never end (`mc__hostfn_wait`: a count above the completion
  cell, which only the running function can advance): a synchronize of its own stream (libcuda hangs,
  `host_fn/sync_self`), and a synchronize of a stream or event that waits on a later function's count (a launch
  after this one, or an event recorded after the launch on the stream). `mc_fini` of its own context, and the
  primary context's release and reset (`mc_device_primary_ctx_release`/`_reset`), are refused as well: each would
  join the worker from itself. Not refused: `mc_free` of a pool piece (`cuMemFreeAsync` is not measured from a
  function).
- A NULL function is `MC_OK` and queues nothing. A bogus or destroyed stream is a caller error
  (`MC_EINVAL` for a foreign stream; a destroyed handle is not detected).

The wait on the channel is the release's own. A fault on that channel skips the function (see Differences).

Unmeasured, chosen here:

- A function that synchronizes another stream whose function is queued behind it on the same context is
  refused (`MC_ENOT_PERMITTED`): the single worker cannot run the later function until this one returns.
  libcuda's behaviour for that case is not probed (`host_func_call` measures only an idle other stream).
- A function that calls into libmc from the worker while the caller thread submits on the same stream is not
  synchronized by libmc: the stream state has no lock. libcuda is thread-safe here; not measured.

## Differences

- intended `host_fn/sync_self` expects `CUDA_ERROR_NOT_PERMITTED`: libcuda's cuStreamSynchronize of the
  function's own stream never returns (TIMEOUT in host_func_sync). libmc refuses it from the function with
  MC_ENOT_PERMITTED and never blocks, which the contract allows (claim 4: "must not"). This is the chosen
  exceed, see Beyond.
- intended `cuMemsetD32Async/order_sentinel`: libmc has no memset, so the twin
  writes the sentinel with `mc_stream_write_value32` on the host allocation. The first write maps libmc's
  2 MiB semaphore block through UVM (the UVM external range calls `wait.libcuda` shows for
  `cuStreamWriteValue32/cell32`); libcuda's memset of its DEVICEMAP allocation made no driver call. The
  order and the values written are the same.
- quirk: libcuda's context is thread-safe. From a host function, while the caller thread runs, a query of
  another stream, a memset on another stream, an event record and query, and a synchronize of an idle stream
  all return CUDA_SUCCESS (`host_func_call`, measured on A2). libmc's rule is one call at a time per context
  (mc.h), so the same calls from a function are safe only while the caller makes no call into that context
  (mc_stream.h, "Threads, inside a function"). No lock is added; the difference is this entry.
- quirk: libcuda makes one thread per context at the first launch and another at context creation, which
  is not a worker (not identified; host_func_threads). The thread counts are printed, free-form, and not
  compared; libmc's worker count is not measured against them.
- intended `cuLaunchHostFunc/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.

## Beyond libcuda

- done `tests/unit/mc_hostfn_test.c:refusals_from_fn`: a synchronize of the function's own stream returns
  MC_ENOT_PERMITTED instead of hanging (`host_fn/sync_self`). The same test covers a wait for a later count,
  `mc_fini` of the function's context, and a function's use of another context's worker flag.
