---
functions: cuMemcpy
family: copy
status: designed
probe: copy/memcpy_linear
sections: cuMemcpy/
hardware: any
---

# cuMemcpy

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpy.md`.

## libmc design

`mc_memcpy` infers the direction from the allocation table, as `cuMemcpy` does; the call is already the twin. Nothing to add.

Measured with the copy twin (`copy/memcpy_linear`; board and driver not recorded): the
linear copies make 0 driver calls from 4 KiB to 64 MiB, pageable or pinned, sync or
async, the same zero as libcuda. The copy goes into the copy engine's method stream,
which `mc` writes itself.

## Beyond libcuda

None needed for the call itself. A pageable copy in libmc needs `mc_host_register` first (`mc/include/mc/mc.h:329`), which libcuda does not. That registration is an extra cost to measure, not a reduction.

## Differences

- gap `cuMemcpy/managed-to-device` (waits: module): the probe's first device-to-device copy: the copy kernels' load
  and the stream's first compute channel, as `cuMemcpyDtoD/device/4KiB/first` (`copy/cuMemcpyDtoD.md`).
