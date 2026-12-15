---
functions: cuIpcGetMemHandle, cuIpcOpenMemHandle, cuIpcCloseMemHandle, cuIpcGetEventHandle, cuIpcOpenEventHandle
family: interop
status: measured
probe: interop/ipc
sections:
hardware: any (two processes on one host). Gate: mc_feature_supported(MC_FEAT_IPC) (proposed)
---

# cuIpcGetMemHandle, cuIpcOpenMemHandle, cuIpcCloseMemHandle, cuIpcGetEventHandle, cuIpcOpenEventHandle

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/ipc.md`.

## libmc design

- `mcl` tier: `mcl_rm_alloc` and `mcl_uvm_map_external` exist (`mc/include/mc/mcl.h`). `UVM_CREATE_EXTERNAL_RANGE` and `RM_DUP_OBJECT` have no wrapper yet. Export and import through the fd controls need wrappers in `mc/driver/` once the handle format is known.
- `mc` tier: `mc_ipc_get_mem(ctx, ptr, &handle)`, `mc_ipc_open_mem(ctx, handle, flags, &ptr)`, `mc_ipc_close_mem(ctx, ptr)`, and the event pair. Refuse a same-process open with the same status libcuda uses, so a test on one process agrees with libcuda.
- Keep the handle bytes opaque in the public header, as CUDA does.

## Beyond libcuda

- idea: Use the RM fd export path for memory handles instead of an opaque
  blob, so the importer can check the exporter's GPU and size before
  mapping. Not measured; needs the handle format first. None verified.
