---
functions: cuDeviceGetUuid, cuDeviceGetLuid
family: init
status: designed
probe: init/device_query
sections: cuDeviceGetUuid/
hardware: any
---

# cuDeviceGetUuid

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDeviceIdentity.md`.

## libmc design

Decided: the GID is copied into the device table at `mc_driver_init`
(`cuInit.md`, `uuid[16]`). `cuDeviceGetUuid` returns the stored bytes. LUID:
`MC_EUNSUPPORTED` on Linux, as `cuDeviceGetLuid` returns NOT_SUPPORTED here.

## Beyond libcuda

None.

## Differences

