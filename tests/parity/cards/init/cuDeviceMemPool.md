---
functions: cuDeviceGetDefaultMemPool, cuDeviceGetMemPool, cuDeviceSetMemPool
family: init
status: designed
probe: init/device_props
sections: cuDeviceGetDefaultMemPool/
hardware: any
---

# cuDeviceGetDefaultMemPool

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDeviceMemPool.md`.

## libmc design

`mc` needs one pool per device, created on first use, built on the same
external-range path as `mc_malloc_device`. Do not add a pool object to the
driver interface; it is a libmc structure.

## Beyond libcuda

None: a pool created in a context whose VA space is registered makes no
`UVM_REGISTER_GPU_VASPACE` round trip in either library; libcuda's
`cuMemPoolCreate` sections in `memory/mem_pool` make none.
