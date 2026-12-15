---
functions: cuMulticastCreate, cuMulticastGetGranularity, cuMulticastAddDevice, cuMulticastBindMem, cuMulticastBindAddr, cuMulticastUnbind
family: interop
status: measured
probe: interop/refusals
sections: cuMulticast
hardware: NVSwitch multicast (NVLink-connected GPUs behind an NVSwitch, Hopper and later). Gate: CU_DEVICE_ATTRIBUTE_MULTICAST_SUPPORTED (132) and mc_feature_supported(MC_FEAT_MULTICAST) (proposed)
---

# cuMulticastCreate, cuMulticastGetGranularity, cuMulticastAddDevice, cuMulticastBindMem, cuMulticastBindAddr, cuMulticastUnbind

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/multicast.md`.

## libmc design

- `mcl` tier: `mcl_rm_alloc` with `NV_MEMORY_MULTICAST_FABRIC` and `NV00FD_CTRL_CMD_ATTACH_GPU` / `ATTACH_MEM` wrappers in `mc/driver/`. Not built.
- `mc` tier: `mc_multicast_create(ctx, &desc, &mc)`, `mc_multicast_get_granularity`, `mc_multicast_add_device`, `mc_multicast_bind_mem`, `mc_multicast_bind_addr`, `mc_multicast_unbind`. Read the attribute at `mc_init`, and set `MC_FEAT_MULTICAST` only when it is 1 and the probe for the class succeeds.
- The granularity query is a pure computation from the page size; it can run without a device if the attribute is known.

## Beyond libcuda

- idea: Expose the granularity for both `RECOMMENDED` and `MINIMUM` without
  a driver call once the page size is known. Not measured on hardware. None
  verified.
