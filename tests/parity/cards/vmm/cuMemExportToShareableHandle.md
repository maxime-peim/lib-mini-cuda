---
functions: cuMemExportToShareableHandle
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemExportToShareableHandle/
hardware: POSIX fd any; fabric handle needs fabric (IMEX), not measurable on the A2
---

# cuMemExportToShareableHandle

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemExportToShareableHandle.md`.

## libmc design

- Tier `mcl`: `mcl_rm_control` (`mcl.h:129`) for `EXPORT_OBJECTS_TO_FD` on the root, and
  `mcl_ioctl` (`mcl.h:62`) for `NV_ESC_ATTACH_GPUS_TO_FD`.
- Tier `mc`: `mc_vmm_export(mc_ctx_t *ctx, mc_vmm_handle_t h, mc_vmm_handle_type_t type, int *fd)`.
  Check the type against the handle's recorded `requestedHandleTypes` before any ioctl.

- Check: `EXPORT_OBJECTS_TO_FD` on a handle created with no type.

## Beyond libcuda

- idea: Libcuda's create-time type is a libcuda rule. The driver may export
  any memory object to an fd given the GPU is attached. libmc could export a
  handle created without the type, if the probe shows the driver accepts it.
  Not yet tested: the `not-requested` refusal happens before any ioctl, so
  the probe does not show the driver's answer.
