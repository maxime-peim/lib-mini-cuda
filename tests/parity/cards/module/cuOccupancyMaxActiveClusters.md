---
functions: cuOccupancyMaxActiveClusters, cuOccupancyMaxPotentialClusterSize
family: module
status: designed
probe: module/occupancy
sections: cuOccupancyMaxActiveClusters
hardware: cluster (sm_90 and up)
---

# cuOccupancyMaxActiveClusters

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuOccupancyMaxActiveClusters.md`.

## libmc design

- **Tier.** `mc`. Not implemented; it needs the cluster launch first
  (`cuLaunchKernelEx`, see `cuLaunchKernel`).
- **Gate.** `MC_FEAT_CLUSTER_LAUNCH` (proposed), set only for sm_90 and up.

## Beyond libcuda

None known. The GPC topology is the input to any better answer, and it is
hardware-specific.
