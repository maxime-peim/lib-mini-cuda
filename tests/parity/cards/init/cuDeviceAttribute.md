---
functions: cuDeviceGetAttribute, cuDeviceComputeCapability, cuDeviceGetTexture1DLinearMaxWidth, cuDeviceGetHostAtomicCapabilities, cuDeviceGetP2PAtomicCapabilities
family: init
status: designed
probe: init/device_query
sections: cuDeviceGetAttribute/
hardware: any
---

# cuDeviceGetAttribute

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDeviceAttribute.md`.

## libmc design

`mc_device_get_attribute` answers from the device table `mc_driver_init`
fills (`cuInit.md`): `mc__device_attribute` in `mc/gpu/device_table.c` reads
`mc_dev_info_t`, with no driver call per attribute. The architecture
descriptors (`mc/arch/`) and `mc_feature_supported()` (`mc_device.h`) are not
used for attributes.

## Beyond libcuda

None decided. The table is the same as libcuda's answer, read once.

## Differences

- gap `cuDeviceGetAttribute/MAX_THREADS_PER_BLOCK`: the table sources only
  the attributes `mc__device_attribute` lists (`mc/gpu/device_table.c`);
  `MAX_THREADS_PER_BLOCK` and every other `CU_DEVICE_ATTRIBUTE` value return
  `MC_EUNSUPPORTED`, so the twin has no such section.
