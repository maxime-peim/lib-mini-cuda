---
functions: cuLaunchCooperativeKernelMultiDevice
family: module
status: designed
probe: none
sections: 
hardware: multi-GPU
---

# cuLaunchCooperativeKernelMultiDevice

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuLaunchCooperativeKernelMultiDevice.md`.

## libmc design

- **Tier.** `mc`. Not implemented. The design is `mc_launch_cooperative` per
  device with an explicit ordering, and the deprecated multi-device call
  is not replicated.

## Beyond libcuda

- idea: Ordering across devices with events, not a single launch call, which
  libcuda documents as deprecated.
