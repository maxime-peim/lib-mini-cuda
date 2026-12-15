---
functions: cuMemcpyAsync
family: copy
status: designed
probe: copy/memcpy_linear
sections: cuMemcpyAsync/
hardware: any
---

# cuMemcpyAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyAsync.md`.

## libmc design

`mc_memcpy_async` (`mc/stream/memcpy.c`) already takes a stream and infers the direction. Nothing to add.

Measured with the copy twin (`copy/memcpy_linear`; board and driver not recorded): the
linear copies make 0 driver calls from 4 KiB to 64 MiB, pageable or pinned, sync or
async, the same zero as libcuda. The copy goes into the copy engine's method stream,
which `mc` writes itself.

## Beyond libcuda

None needed for the call itself. A pageable copy in libmc needs `mc_host_register` first (`mc/include/mc/mc.h:329`), which libcuda does not. That registration is an extra cost to measure, not a reduction.
