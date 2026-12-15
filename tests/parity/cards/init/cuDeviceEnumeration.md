---
functions: cuDeviceGet, cuDeviceGetCount, cuDeviceGetByPCIBusId, cuDeviceGetPCIBusId
family: init
status: designed
probe: init/device_query
sections: cuDeviceGetCount/
hardware: any
---

# cuDeviceGet

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDeviceEnumeration.md`.

## libmc design

Decided: `mc_driver_init` builds the device table with every GPU in ordinal
order (`cuInit.md`). `CUDA_VISIBLE_DEVICES` and `CUDA_DEVICE_ORDER` are
applied when the table is built. `cuDeviceGet`, the count and the PCI
lookups are table reads. `mc_init_params_t.device` selects an entry by ordinal
(`mc/include/mc/mc.h:214`); today it selects a minor (see `cuInit.md`).
`CUDA_DEVICE_ORDER=FASTEST_FIRST` is taken as PCI order. That is unmeasured:
both GPUs here are A2s, so the two orders cannot differ.

## Beyond libcuda

None decided. Hot-plug (`GPU_GET_ATTACHED_IDS` again) is not a goal.

## Differences

- gap `cuDeviceGet/0`: `cuDeviceGet` and `cuDeviceGetByPCIBusId` have no
  libmc function; an ordinal is the handle (`mc_device_get_*` take it
  directly), so the twin has no such section.
