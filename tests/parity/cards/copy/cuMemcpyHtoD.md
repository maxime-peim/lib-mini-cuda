---
functions: cuMemcpyHtoD, cuMemcpyHtoDAsync
family: copy
status: designed
probe: copy/memcpy_linear
sections: cuMemcpyHtoD
hardware: any
---

# cuMemcpyHtoD

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyHtoD.md`.

## libmc design

`mc_memcpy` (`mc/stream/memcpy.c`) routes as libcuda does (research `stream/pool_map`): a
pinned or registered source of at most 24576 bytes (`MC_INLINE_COPY_MAX`) is written inline on
the stream's graphics channel (compute `LOAD_INLINE_DATA`, `mc__compute_write_inline`); a larger
one is a copy-engine launch on the context's first copy TSG. Still to match:

- pageable sources staged through two 1 MiB buffers, one launch per chunk, where libmc today requires `mc_host_register` first;
- `SET_OBJECT` once per channel, not per copy, and the timestamped release.

## Beyond libcuda

None needed for the call itself. A pageable copy in libmc needs `mc_host_register` first (`mc/include/mc/mc.h:329`), which libcuda does not. That registration is an extra cost to measure, not a reduction.
