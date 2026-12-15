# stream family: streams, events, host functions, stream capture

libcuda's side of this family (what libcuda does, measured) is libcuda-research's `cards/stream/README.md`.

## libmc today

Streams run on the context's channel pool (`mc/channel/pool.c`), as libcuda's do
(libcuda-research `stream/pool_map`, `stream/pool_pick`, NVIDIA A2, 615.71.09):

- `mc_stream_create` and `mc_stream_destroy` make no driver call. A stream takes
  a graphics channel at its first graphics work and a copy TSG's channel at its
  first copy-TSG copy in each direction, by the decoded pick
  (`mc__pool_pick_gr`: the least recently used channel on the runqueue the
  latest graphics submission did not use; `mc__pool_pick_copy`: the least
  recently used). The default stream is on each TSG's channel 1.
- Copies go where libcuda's go (`queue_copy`, `mc/stream/memcpy.c`): device,
  managed, and host-managed copies as libmc's copy kernel on the graphics
  channel; host to device inline on the graphics channel up to 24 KiB, else on
  the copy TSG to the device; device to host on the copy TSG from it; host to
  host on the CPU.
- `mc_stream_wait_event` submits nothing: the acquire leads the stream's next
  submission, and a query, synchronize or event of the stream includes the
  waits it holds.
- Blocking order (`stream/blocking_order`, `stream/per_thread`): a blocking stream
  (`mc_stream_create`, flags 0) and the NULL stream wait for each other's pending
  work on the GPU, both ways, and a non-blocking or a second blocking stream
  does not; the per-thread stream follows the NULL stream as a blocking one does.
  `MC_STREAM_LEGACY` is the NULL stream and `MC_STREAM_PER_THREAD` the calling
  thread's stream on the context (`mc/stream/stream.c`, `begin_ordered`,
  `thread_stream`).
- A GPU fault poisons the context (`mc__ctx_fault`).

Not measured, chosen and commented in the code:

- Which copy TSG each direction uses on a pool with other than two copy TSGs
  (`mc__pool_copy_tsg`: the first to the device, the last from it). Hopper's
  pool is not decoded; measure on the next H100 run.
- Copy TSG C's pick after the wrap (TSG B's was decoded; C is assumed the same).
- Whether libcuda's asynchronous host-to-host copy waits for the stream's
  earlier work or blocks (`host_copy` waits and blocks).
- What libcuda does for a prefetch or a free on a stream holding only waits
  (`mc__stream_point` submits them first).
- Where libcuda keeps its QMDs and constant buffers (libmc: an arena per
  graphics channel, made with the pool).

## Feature gates

- `MC_FEAT_CIG_CAPTURE`: CIG capture (`cuStreamBeginCaptureToCig`,
  `cuStreamEndCaptureToCig`), gated by `CU_DEVICE_ATTRIBUTE_D3D12_CIG_SUPPORTED`
  (`cuda.h:952`). It needs Windows and a Direct3D 12 command queue (`cuda.h:2589`);
  libmc on Linux cannot run it.
- `MC_FEAT_GREEN_CONTEXT`: partitioned devices. On the A2 libcuda returns NULL and
  10 SMs (`cuStreamGreenCtx.md`).
- `MC_FEAT_FLUSH_REMOTE_WRITES`: `CU_STREAM_WAIT_VALUE_FLUSH` and
  `CU_STREAM_MEM_OP_FLUSH_REMOTE_WRITES`, gated by
  `CU_DEVICE_ATTRIBUTE_CAN_FLUSH_REMOTE_WRITES` (`cuda.h:826`). Not measured on the
  A2; verify on a board that reports it.

## Implementation plan (ordered)

1. Done: the pool (graphics TSG with 8 channels, a copy TSG of 4 per
   asynchronous copy engine), built with the context.
2. Done: `mc_stream_create` without a driver call, bound at first use by the
   decoded pick. The twin `stream/stream_create` matches but for streams 9
   and 25 (the undecoded 2 MiB block).
3. Done: pool channels carry fault notifiers; a fault poisons the context.
4. Done: host functions and callbacks on one worker thread per context
   (`stream/hostfn.c`), with the refusals from inside a function. Measured by
   the `stream/host_func*` probes; the thread count is free-form.
5. Stream memory operations: write and wait values, batch. Test: the
   `stream/wait` probe; the twin needs the new calls.
6. Timing events: decode the timestamp method and the slot layout (needs the
   memory bytes). Test: elapsed time against the `stream/event` probe's 1.635 ms.
7. Attributes: priority once the read-back question is settled.
8. Capture: after the graph family.
