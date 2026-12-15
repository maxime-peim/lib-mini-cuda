---
functions: cuFlushGPUDirectRDMAWrites
family: interop
status: measured
probe: interop/rdma_flush
sections:
hardware: any GPU with GPUDirect RDMA flush support (the attribute reports the option). The A2 reports HOST support and no ordering.
---

# cuFlushGPUDirectRDMAWrites

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/rdma_flush.md`.

## libmc design

- `mc` tier: `mc_flush_gpudirect_rdma_writes(ctx, target, scope)`. Read the two attributes at `mc_init`, return success with no work when the flush option is absent, and implement the HOST option as libcuda does (no ioctl). Test it against the probe's output.
- Keep the attribute values as the source of truth. Do not hardcode the A2 values.

## Beyond libcuda

None verified. The call is a no-op on this device, so there is no faster
path to measure.
