---
functions: cuLaunchCooperativeKernel
family: module
status: measured
probe: module/launch
sections: cuLaunchCooperativeKernel
hardware: any
---

# cuLaunchCooperativeKernel

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuLaunchCooperativeKernel.md`.

## libmc design

- **Tier.** `mc`. A cooperative launch is `mc_launch_kernel` with a check
  first: compute the co-resident limit from the occupancy computation and
  refuse a larger grid with `MC_EINVAL` before queuing, as libcuda does.
- **Gap.** No flag. Add `mc_launch_cooperative` that runs the check and then
  `mc_launch_kernel`. The QMD bit for cooperative launch must come from the
  pinned headers; establish it before writing (CLAUDE.md, invariants).

## Beyond libcuda

None for the single-device case. The occupancy check can be made per kernel
and cached, since it depends only on the function and block size.
