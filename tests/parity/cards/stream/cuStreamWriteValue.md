---
functions: cuStreamWriteValue32, cuStreamWriteValue64
family: stream
status: parity
probe: stream/memops
also: stream/wait, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamWriteValue
hardware: any
---

# cuStreamWriteValue

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamWriteValue.md`.

## libmc design

A NULL context is libcuda's "no current context": a live stream names its own context and the call works, as libcuda's (`stream/stream_states`, `no_ctx`); the NULL stream names none, and the call is `MC_ECONTEXT`, as libcuda's `CUDA_ERROR_INVALID_CONTEXT` (`stream/null_handles`, `<fn>/no_ctx/null`).

`mc_stream_write_value32` and `mc_stream_write_value64` submit a MEMBAR, then a release of the value to the cell with no WFI, on the stream's channel (`mc__write_membar`, `mc__write_sem_value`, mc/hal/methods.c). The only flag is DEFAULT; NO_MEMORY_BARRIER and undefined bits are MC_EINVAL.

A cell is written through the stream's channel with the semaphore methods. The channel's semaphore address field is 40 bits, so a cell at or above 2^40 (libmc's device windows) is reached through its block's alias: a second UVM external range of the block's memory at a VA-pool address, mapped at the first stream memory operation on the cell and freed with it (`mc__alloc_alias`, mc/memory/alloc.c; `sema_va`, mc/stream/memops.c). Each cell gets its own pair, as libcuda's second cell in a block does (`cuStreamWriteValue32/cell_second_block_member`). libcuda makes the same pair at a cell's first use (`cards/stream/cuStreamWriteValue.md` in libcuda-research).

Every cell is looked up in the allocation table whatever its address (`sema_va`, mc/stream/memops.c). It must be aligned to its width (4 bytes for 32-bit, 8 for 64-bit), lie in a live device or host block piece, and have its op's bytes inside that block; otherwise MC_EINVAL, which libcuda returns for a misaligned cell, a pageable or static host address, a freed cell, and a 64-bit write crossing the block's end (`stream/memops`, measured). A cell past its allocation but inside its block is accepted, as libcuda accepts it (`cuStreamWriteValue64/tiny4_tail`).

Large blocks: a block's first stream write maps the block's whole length (one UVM pair, as libcuda's). The VA pool that holds
the aliases is sized as libcuda's stream-alias reservation, 4 GiB per visible GPU plus 2 MiB, at `mc_driver_init`
(`MC_VA_POOL_BYTES`, mc/base/limits.h). When the pool is full, an alias takes libcuda's first free overflow slot: `0x100000000`, then `0x500000000` while that is
taken, for 2 GiB and 4 GiB blocks alike (`mc__va_alias_reserve`, mc/gpu/vaspace.c). A slot holds one PROT_NONE mapping of
the block's size, below 2^40 (the semaphore address field is 40 bits). libmc keeps a slot table, so a held slot costs no
call, as in libcuda's trace. Measured: `stream/memops`, `cuStreamWriteValue32/large4g_second_first_chunk`,
`large4g_third_first_chunk`, `large2g_b_first_chunk` and `large2g_c_first_chunk`. A fourth overflow with both slots held is
MC_EALLOC; not measured against libcuda.

Not measured: a cell in stream-ordered pool memory (`mc_malloc_async`), managed memory or registered host memory is refused with `MC_EINVAL`, since libmc has no alias for those kinds yet; libcuda's probe uses `cuMemAlloc` and `cuMemAllocHost` cells only. The same holds for `mc_stream_wait_value32/64` and `mc_stream_batch_mem_op`.

## Differences

None.
- intended `cuStreamWriteValue32/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.

## Beyond libcuda

None.
