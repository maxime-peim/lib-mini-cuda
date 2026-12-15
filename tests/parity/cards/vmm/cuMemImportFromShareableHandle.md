---
functions: cuMemImportFromShareableHandle
family: vmm
status: designed
probe: vmm/lifecycle
sections: cuMemImportFromShareableHandle/
hardware: POSIX fd any; fabric handle needs fabric (IMEX), not measurable on the A2
---

# cuMemImportFromShareableHandle

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/vmm/cuMemImportFromShareableHandle.md`.

## libmc design

- Tier `mcl`: `mcl_rm_control` with `NV0000_CTRL_CMD_OS_UNIX_IMPORT_OBJECTS_FROM_FD`, and the
  `GET_EXPORT_OBJECT_INFO` query first (`mcl.h:129`).
- Tier `mc`: `mc_vmm_import(mc_ctx_t *ctx, mc_vmm_handle_type_t type, int fd, mc_vmm_handle_t *out)`.
  Read the size from `GET_SURFACE_INFO` and record it, so the import has a size before
  any map.

## Beyond libcuda

- idea: None measured yet. A libmc import could take a range of the exported
  object if the driver's `objects[]` and `index` fields support it. Not
  tested.
