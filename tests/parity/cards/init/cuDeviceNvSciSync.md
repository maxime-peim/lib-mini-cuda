---
functions: cuDeviceGetNvSciSyncAttributes
family: init
status: designed
probe: init/device_props
sections: cuDeviceGetNvSciSyncAttributes/
hardware: NvSciSync library
---

# cuDeviceGetNvSciSyncAttributes

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDeviceNvSciSync.md`.

## libmc design

Not planned for `mc` until an NvSciSync interop path exists. The
semaphore design belongs to the stream family.

## Beyond libcuda

None.
