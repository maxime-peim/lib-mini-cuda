---
functions: cuStreamWaitValue32, cuStreamWaitValue64
family: stream
status: parity
probe: stream/memops
also: stream/wait, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamWaitValue
hardware: any
---

# cuStreamWaitValue

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamWaitValue.md`.

## libmc design

A NULL context is libcuda's "no current context": a live stream names its own context and the call works, as libcuda's (`stream/stream_states`, `no_ctx`); the NULL stream names none, and the call is `MC_ECONTEXT`, as libcuda's `CUDA_ERROR_INVALID_CONTEXT` (`stream/null_handles`, `<fn>/no_ctx/null`).

`mc_stream_wait_value32` and `mc_stream_wait_value64` submit an acquire of the cell against the value, with the acquire-switch bit (`mc__write_sem_wait`). GEQ, EQ, AND and NOR are the conditions; FLUSH is MC_EUNSUPPORTED on the A2, which cannot flush remote writes (`measured: A2 615.71.09; varies with the board's CAN_FLUSH_REMOTE_WRITES`), and any other bit is MC_EINVAL. NOR is measured on the A2 only (`measured: A2 615.71.09; varies with the board's NOR support`).

A cell is written through the stream's channel with the semaphore methods. The channel's semaphore address field is 40 bits, so a cell at or above 2^40 (libmc's device windows) is reached through its block's alias: a second UVM external range of the block's memory at a VA-pool address, mapped at the first stream memory operation on the cell and freed with it (`mc__alloc_alias`, mc/memory/alloc.c; `sema_va`, mc/stream/memops.c). Each cell gets its own pair, as libcuda's second cell in a block does (`cuStreamWriteValue32/cell_second_block_member`). libcuda makes the same pair at a cell's first use (`cards/stream/cuStreamWriteValue.md` in libcuda-research).

## Beyond libcuda

None.

## Differences

- intended `cuStreamWaitValue32/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.
