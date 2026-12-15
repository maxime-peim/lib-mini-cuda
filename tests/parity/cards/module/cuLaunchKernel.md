---
functions: cuLaunchKernel, cuLaunchKernelEx
family: module
status: measured
probe: module/launch
also: module/fault
sections: cuLaunchKernel
hardware: any
---

# cuLaunchKernel

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuLaunchKernel.md`.

## libmc design

- **Tier.** `mc`. `mc_launch_kernel` (`mc/module/module.c:621`) builds the QMD
  and CB0 in the channel's arena, then rings the doorbell through
  `mc__channel_publish`. That matches libcuda's per-launch path.
- **No setup on the first launch.** A launch runs on the stream's graphics
  channel of the context's pool, whose launch arena the pool build makes, so
  the first launch makes no driver call, as libcuda's (`cuLaunchKernel/fill/first`).
- **A fault poisons the context**, as libcuda's (`module/fault`): every later
  call returns it (`mc__ctx_fault`, through `MC_CTX_GUARD`).
- **Local memory.** `describe_block` refuses `local_bytes != 0` with
  `MC_EUNSUPPORTED` (`module.c:603`). The spill twin shows it:
  `cuLaunchKernel/spill/first -> 9`. See the local-memory design in `cuLaunch`'s card.
- **Cluster.** No cluster support. Add `MC_FEAT_CLUSTER_LAUNCH` (sm_90 and up),
  and set `CU_LAUNCH_ATTRIBUTE_CLUSTER_DIMENSION` in the QMD for Hopper only.

## Beyond libcuda

None yet.

## Differences

- gap `cuLaunchKernel/fault-misaligned`: libcuda reports a misaligned load as
  `CUDA_ERROR_MISALIGNED_ADDRESS` and a trap as `CUDA_ERROR_LAUNCH_FAILED`.  RM
  reports both as a graphics exception (error code 13), which is all libmc
  reads, so libmc gives both `CUDA_ERROR_LAUNCH_FAILED`.  Telling them apart
  needs the SM's exception state, which libmc does not read yet.  An MMU fault
  (code 31) is `CUDA_ERROR_ILLEGAL_ADDRESS` on both sides.
- gap `cuLaunchKernelEx/fill/cluster2`: libmc reads no cluster dimension, so the twin runs a plain 64-block launch, which succeeds. The probe's own comment says the cluster-of-2 launch is refused on sm_86, and its status is printed with `printf`, so the export records no value for it.
