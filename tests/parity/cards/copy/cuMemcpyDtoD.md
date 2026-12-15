---
functions: cuMemcpyDtoD, cuMemcpyDtoDAsync
family: copy
status: designed
probe: copy/memcpy_linear
sections: cuMemcpyDtoD, work/
hardware: any
---

# cuMemcpyDtoD

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyDtoD.md`.

## libmc design

The `work/` sections of `memory/mem_pool_track` are device-to-device copies on
the pool's streams, so this card holds them.

`mc_memcpy` (`mc/stream/memcpy.c`) and `mc_memcpy_async` already do this: `resolve_copy` finds both buffers in the allocation table and `queue_copy` picks the engine. A copy with host memory on either side goes to `enqueue_copy`, which writes the NVC8B5 methods through `mc__write_transfer_methods` (`mc/hal/methods.c`), and `mc__channel_publish` rings the doorbell.

Measured with the copy twin (`copy/memcpy_linear`; board and driver not recorded): the
host copies make 0 driver calls from 4 KiB to 64 MiB, pageable or pinned, sync or
async, the same zero as libcuda. The copy goes into the copy engine's method stream,
which `mc` writes itself.

A device-to-device or managed copy is a launch of libmc's own copy kernel
(`mc/stream/kernels/copy.cu`, one cubin per architecture in `mc/arch/<arch>/copy_cubin.h`)
on the stream's compute channel, as libcuda runs it (libcuda-research `stream/pool_map`):
the widest of `mc_copy_16`, `mc_copy_4` and `mc_copy_1` both pointers' alignment allows,
then `mc_copy_1` for the bytes left over, one thread per element. On an NVIDIA A2
(615.71.09), 1 GiB, best of 10: libmc's kernel 83 GB/s, libcuda's 84, libmc's copy engine
45. Where the kernel cannot be loaded (no cubin, no `MC_FEAT_KERNEL_LAUNCH`, a failed load)
the copy engine runs the copy.

## Beyond libcuda

None needed for the call itself. A pageable copy in libmc needs `mc_host_register` first (`mc/include/mc/mc.h:329`), which libcuda does not. That registration is an extra cost to measure, not a reduction.

## Differences

- gap `cuMemcpyDtoD/device/4KiB/first` (waits: module): the context's first device-to-device copy loads libmc's copy kernels
  (`copy_kernels`, `mc/stream/memcpy.c`): a device block for the code, a host
  staging block, a copy and the staging block's release, where libcuda's code
  heap makes no call (`module/cuModuleLoad.md`). Closes with the module
  family's code heap.
- gap `cuMemcpyDtoDAsync/busy` (waits: module): the probe's first device-to-device copy loads the copy kernels, as `cuMemcpyDtoD/device/4KiB/first` (`copy/cuMemcpyDtoD.md`).
- gap `cuMemcpyDtoDAsync/after-prefetch` (waits: module): the probe's first device-to-device copy loads the copy kernels, as `cuMemcpyDtoD/device/4KiB/first` (`copy/cuMemcpyDtoD.md`).
- gap `work/a/before` (waits: module): the probe's first device-to-device copy loads the copy kernels, as `cuMemcpyDtoD/device/4KiB/first` (`copy/cuMemcpyDtoD.md`).
