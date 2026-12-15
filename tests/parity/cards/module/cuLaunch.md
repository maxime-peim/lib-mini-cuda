---
functions: cuLaunch, cuLaunchGrid, cuLaunchGridAsync, cuFuncSetBlockShape, cuParamSetv, cuParamSeti, cuParamSetf, cuParamSetSize, cuParamSetTexRef
family: module
status: measured
probe: module/launch
sections: cuParamSet
hardware: any
---

# cuLaunch

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuLaunch.md`.

## libmc design

- **Tier.** `mc`. Not needed for new code. The legacy path is a convenience
  over `mc_launch_kernel`: a per-function record of block and parameters,
  then one `mc_launch_kernel` call. It costs little and is cheap to provide.
- **Refusal.** None of this is refused; the same local-memory refusal as
  `cuLaunchKernel` applies (`describe_block`, `module.c:603`).

## Beyond libcuda

None. The legacy API adds nothing a launch does not already do.
