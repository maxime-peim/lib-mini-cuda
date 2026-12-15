---
functions: cuMemcpyDtoH, cuMemcpyDtoHAsync
family: copy
status: designed
probe: copy/memcpy_linear
sections: cuMemcpyDtoH
hardware: any
---

# cuMemcpyDtoH

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyDtoH.md`.

## libmc design

`mc_memcpy` (`mc/stream/memcpy.c`) and `mc_memcpy_async` already do this: `resolve_copy` finds both buffers in the allocation table, `enqueue_copy` writes the NVC8B5 methods through `mc__write_transfer_methods` (`mc/hal/methods.c:99`), and `mc__channel_publish` rings the doorbell. Nothing to add for the linear forms. The HtoD, DtoH and DtoD directions are one code path in libmc.

Measured with the copy twin (`copy/memcpy_linear`; board and driver not recorded): the
linear copies make 0 driver calls from 4 KiB to 64 MiB, pageable or pinned, sync or
async, the same zero as libcuda. The copy goes into the copy engine's method stream,
which `mc` writes itself.

## Beyond libcuda

None needed for the call itself. A pageable copy in libmc needs `mc_host_register` first (`mc/include/mc/mc.h:329`), which libcuda does not. That registration is an extra cost to measure, not a reduction.

The timing probe puts a 64 MiB pageable DtoH at 4.4 to 4.7 GB/s and the pinned one at 6.4 to 6.5 GB/s on this device (untraced, shared GPU, two runs). The gap is the cost a pinned buffer avoids; a fixed-size pinned pool would remove it for libmc's own staging.
