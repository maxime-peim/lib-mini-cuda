---
functions: cuStreamCreate, cuStreamCreateWithPriority
family: stream
status: parity
probe: stream/stream_create
also: stream/priority_clamp, stream/blocking_order, stream/per_thread, stream/stream_states, stream/stream_claims
sections: cuStreamCreate, cuStreamCreateWithPriority, race/, touch/, acq/, rebind/, pt/
hardware: any
---

# cuStreamCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamCreate.md`.

## libmc design

`mc_stream_create` and `mc_stream_create_with_priority` (`mc/stream/stream.c`, `stream_new`) make no driver call, as libcuda's:
a stream is a place on the context's channel pool (README, "Channel pool"). It takes a graphics channel at its
first graphics work and a copy TSG's channel at its first copy-TSG copy each way, by the pool's pick
(`mc__pool_pick_gr`, `mc__pool_pick_copy`), which follows the rule libcuda's choice was decoded to (libcuda-research
`stream/pool_pick`).

Flags: `MC_STREAM_NON_BLOCKING` (0x1) and 0 are accepted, any other bit is `MC_EINVAL` (`mc__stream_flags_valid`,
`mc/stream/props.c`), as `cuStreamCreate/flags_0x3` and `/flags_0x8` measured. The flags are kept for
`mc_stream_get_flags`.

Priority: clamped to `[MC_STREAM_PRIORITY_GREATEST, MC_STREAM_PRIORITY_LEAST]` = [-5, 0] (`mc__stream_clamp_priority`).
measured: NVIDIA A2, 615.71.09; the range is the one libcuda reports, and is not read from the driver here, so it
may vary with the board and release (unmeasured on others). The priority is kept and reported; it changes no
submission, as libcuda's measured submissions do not change (libcuda-research `stream/priority_one`).

`mc_stream_destroy` neither waits for the stream's work nor gives a channel back, as libcuda's
(`stream/cuStreamDestroy.md`).

Blocking order (`stream/blocking_order`, `stream/per_thread`; libcuda-research `cards/stream/cuStreamCreate.md`): a
blocking stream (flags 0, which `mc_stream_create` makes) and the NULL stream wait on the GPU for each other's pending
work, both ways; a non-blocking stream and two blocking streams wait for nothing. The wait is a semaphore acquire at the
head of the submission (`begin_ordered`, `mc/stream/stream.c`), on the other stream's last point: it is emitted only
while that point is pending, and a point that has passed is not waited for, as libcuda's is elided. The NULL stream
owes every blocking and per-thread stream of its context; a blocking or per-thread stream owes the NULL stream only.
The waits are the stream's owed waits (`mc__stream_owe`), so the eight-entry table bounds them: a full table is first
submitted as a join, which the stream's later work follows. `MC_STREAM_LEGACY` is the NULL stream;
`MC_STREAM_PER_THREAD` is the calling thread's own stream on the context, made at first use with flags 0, priority 0,
and kept in thread-local storage keyed by the context's serial. Measured: the per-thread probe's 29 verdicts match libcuda's
export (`stream/per_thread`, A a fill kernel as in `blocking_order`, both sides' memset-A equivalent).

## Beyond libcuda

None.

## Differences

- intended `cuStreamCreate/default/09`: libcuda allocates a 2 MiB vidmem block (`RM_ALLOC NV01_MEMORY_LOCAL_USER`, one
  UVM external range and its map) at the 9th stream, and at the 25th and 41st (period 16). libmc allocates nothing at
  creation: its pool is host state. The block's contents are not decoded (libcuda-research `cards/stream/cuStreamCreate.md`,
  open question), and memory nobody has attributed is not allocated for parity (the layout decision, 2026-12-15).
  What it costs libcuda: `CUDA_ERROR_OUT_OF_MEMORY` is possible at those creations (root/stream_oom.sh measures it).
- intended `cuStreamCreate/default/25`: the 2 MiB block at the 25th stream, as above.
- intended `cuStreamCreate/nonblocking/first`: the 2 MiB block at the 41st stream (a `NON_BLOCKING` stream: the flag
  does not change it), as above.
- timing `race/base/memset/nb/r1` expects `B after A | B before A`: a compute race (the NULL memset of 1 over 2 GiB, then a
  non-blocking memset of 2 over the tail). libcuda answered "B before A" in this round and "B after A" in the other two;
  the other compute pairs answer "B after A" in every round. Compute verdicts are not evidence of ordering (libcuda-research
  `cards/stream/cuStreamCreate.md`, base), so either answer passes.
- gap `pt/ctx_destroy/destroy`: libcuda's context destroy with a per-thread stream in use makes 168 driver calls
  (research `cards/stream/cuStreamCreate.md`, "Special streams"); libmc's `mc_fini` on that context makes its own release
  calls. The two sets are not the same and are not decoded; the status is the same (CUDA_SUCCESS).
- intended `cuStreamCreate/oom_rlimit` expects `CUDA_SUCCESS`: under an address-space limit at the process's size
  libcuda's 55th new stream is `CUDA_ERROR_OUT_OF_MEMORY` (`stream/stream_claims`); libmc's stream is a small heap
  record, and its 64 creations fit. libmc returns MC_EALLOC when that record cannot be had.
- intended `cuStreamCreateWithPriority/oom_rlimit` expects `CUDA_SUCCESS`: the same.
