---
functions: cuDeviceGetName, cuDeviceTotalMem, cuDeviceGetProperties
family: init
status: designed
probe: init/device_query
sections: cuDeviceGetName/
hardware: any
---

# cuDeviceGetName

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDeviceProperties.md`.

## libmc design

Decided: name and total memory are filled in the device table at
`mc_driver_init` (`cuInit.md`). `cuDeviceGetProperties` is answered from the
table. The two values it reports (1024 and 49152) need a source that is not
yet known (open); until one is found, libmc does not fill those two fields.
- The five `0x2080 9xxx` and `0x2080 axxx` controls that `cuDeviceGetProperties`
  issues are not in the open headers, so libmc does not call them.

## Beyond libcuda

- idea: Cache the name and total memory. libcuda re-queries the name on
  every call, which costs one ioctl and returns the same string.

## Differences

- intended `cuDeviceGetProperties/first`: libmc does not issue the five
  controls `0x20809009`, `0x20809064`, `0x20809001`, `0x2080a084`,
  `0x2080a026`, which the open headers do not define; raw ids recorded here.
- intended `cuDeviceGetName/first`: libmc caches the name once (see Beyond);
  the call count differs by design, not the result.
