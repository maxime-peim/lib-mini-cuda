---
functions: cuStreamAttachMemAsync
family: stream
status: parity
probe: stream/memops
also: stream/wait, stream/stream_states, stream/null_handles, stream/dead_handles, stream/stream_claims
sections: cuStreamAttachMemAsync
hardware: any
---

# cuStreamAttachMemAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamAttachMemAsync.md`.

## libmc design

`MC_STREAM_ATTACH_SINGLE` on the NULL stream is `MC_EINVAL`, as libcuda's `CUDA_ERROR_INVALID_VALUE` (`stream/stream_claims`, `null_single`). Unmeasured, chosen here: the legacy and per-thread handles are accepted (code comment in `mc/stream/memops.c`).

A NULL context is libcuda's "no current context": a live stream names its own context and the call works, as libcuda's (`stream/stream_states`, `no_ctx`); the NULL stream names none, and the call is `MC_ECONTEXT`, as libcuda's `CUDA_ERROR_INVALID_CONTEXT` (`stream/null_handles`, `<fn>/no_ctx/null`).

`mc_stream_attach_mem_async` checks its flags (GLOBAL, HOST or SINGLE, else MC_EINVAL), then answers as libcuda does on
the A2 (`stream/memops`, `stream/wait`): a managed allocation (`MC_ALLOC_MANAGED`, `mc_malloc_managed`) attaches with
MC_OK and submits nothing, as libcuda's managed attach makes no driver call. Pageable host memory (an address that is
no allocation of the context) attaches with MC_OK, length 4096 and length 0 alike, on the NULL stream too, when the
device reports PAGEABLE_MEMORY_ACCESS (`ctx->uvm_pageable`); without it, that case is refused (not measured: the A2 GPUs
here report the access, so the refusal cannot be measured on this host). Device and pinned host memory are MC_EINVAL, as libcuda refuses
them. Registered host memory (`mc_host_register`, `MC_ALLOC_HOST_REGISTERED` in the allocation table) is MC_EINVAL by its
host address, and by its device address (`mc_gpu_va`: the lookup finds the registration from that address too; the
mechanism is not separately checked), as libcuda refuses both (`cuStreamAttachMemAsync/registered_host`, `registered_devptr`, measured in `stream/memops`). A NULL
address is MC_EINVAL, as libcuda returns INVALID_VALUE (`cuStreamAttachMemAsync/null_address`, measured).

## Differences

None.
- intended `cuStreamAttachMemAsync/dead/` expects `not run`: a made-up or destroyed handle is a caller error in libmc
  (`mc_stream.h`, the user's decision of 2026-12-14); libcuda faults on each (`killed by SIGSEGV`,
  `stream/dead_handles`, one case per process), and the twin makes none of the calls.

## Beyond libcuda

None.
