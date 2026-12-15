---
functions: cuDeviceRegisterAsyncNotification, cuDeviceUnregisterAsyncNotification
family: init
status: designed
probe: init/device_props
sections: cuDeviceRegisterAsyncNotification/
hardware: any
---

# cuDeviceRegisterAsyncNotification

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDeviceAsyncNotification.md`.

## libmc design

Defer. A notification API is only needed once a caller needs one; `mc` does
not have an event source to hook yet.

## Beyond libcuda

None measured.
