---
functions: cuImportExternalSemaphore, cuDestroyExternalSemaphore
family: interop
status: measured
probe: interop/ext_semaphore
sections:
hardware: the success path needs an exported CUDA-compatible semaphore (Vulkan, D3D12 fence, or sync fd). Only the refusal path is measured here.
---

# cuImportExternalSemaphore, cuDestroyExternalSemaphore

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/external_semaphore.md`.

## libmc design

- `mcl` tier: the `GET_EXPORT_OBJECT_INFO` wrapper proposed in the `external_memory` card, plus an import wrapper for the semaphore class.
- `mc` tier: `mc_import_external_semaphore(ctx, &desc, &sem)` that returns `MC_EINVAL` for an fd the RM refuses, and documents the mapping from `CUDA_ERROR_UNKNOWN` to libmc's status. Do not copy the `UNKNOWN` code: it hides the cause.
- Signal and wait are in the `external_semaphore_signal` card.

## Beyond libcuda

- idea: Return the RM status (`INVALID_PARAMETER`) as its own libmc code
  instead of `UNKNOWN`. This is a choice libcuda makes; the driver gives
  enough to do better.
