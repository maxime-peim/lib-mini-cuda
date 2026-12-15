---
functions: cuDeviceGetCliqueCount, cuDeviceGetCliqueInfo, cuDeviceGetFabricClusterUuid
family: init
status: designed
probe: none
sections: none
hardware: NVLink fabric / multi-node (IMEX)
---

# cuDeviceGetCliqueCount

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDeviceFabric.md`.

## libmc design

`mc` keeps the calls behind `mc_feature_supported(...)` with a
new `MC_FEAT_FABRIC` (not in `mc/include/mc/mc.h` yet; the enum ends at
`MC_FEAT_KERNEL_LAUNCH`). Without it, return `MC_EUNSUPPORTED`. Build them
after the NVLink P2P path, which is itself not on this machine.

## Beyond libcuda

None: not assessed; no trace.
