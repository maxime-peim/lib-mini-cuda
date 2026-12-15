---
functions: cuStreamBatchMemOp
family: stream
status: parity
probe: stream/memops
also: stream/wait, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamBatchMemOp
hardware: any
---

# cuStreamBatchMemOp

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamBatchMemOp.md`.

## libmc design

A NULL context is libcuda's "no current context": a live stream names its own context and the call works, as libcuda's (`stream/stream_states`, `no_ctx`); the NULL stream names none, and the call is `MC_ECONTEXT`, as libcuda's `CUDA_ERROR_INVALID_CONTEXT` (`stream/null_handles`, `<fn>/no_ctx/null`).

`mc_stream_batch_mem_op` submits the ops as one submission and one GPFIFO entry: a MEMBAR before each write, the write or wait, then the stream's release (`submit`, mc/stream/memops.c). A batch of no ops submits the MEMBAR and the release, as libcuda does. Flags must be 0 and the count at most 255 (MC_EINVAL otherwise). BARRIER with flags 0 is SUCCESS on the A2 and submits a MEMBAR; other barrier flags are MC_EINVAL, unmeasured. FLUSH_REMOTE_WRITES is MC_EUNSUPPORTED (NOT_SUPPORTED on the A2, measured in `cuStreamBatchMemOp/flush_remote_writes`). Op type 8 is MC_EINVAL (INVALID_VALUE on the A2, measured in `cuStreamBatchMemOp/atomic_reduction`; the type is not in the pinned cuda.h).

A cell is written through the stream's channel with the semaphore methods. The channel's semaphore address field is 40 bits, so a cell at or above 2^40 (libmc's device windows) is reached through its block's alias: a second UVM external range of the block's memory at a VA-pool address, mapped at the first stream memory operation on the cell and freed with it (`mc__alloc_alias`, mc/memory/alloc.c; `sema_va`, mc/stream/memops.c). Each cell gets its own pair, as libcuda's second cell in a block does (`cuStreamWriteValue32/cell_second_block_member`). libcuda makes the same pair at a cell's first use (`cards/stream/cuStreamWriteValue.md` in libcuda-research).

## Beyond libcuda

None.

## Differences

- intended `cuStreamBatchMemOp/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
