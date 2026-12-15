---
functions: cuImportExternalMemory, cuExternalMemoryGetMappedBuffer, cuExternalMemoryGetMappedMipmappedArray, cuDestroyExternalMemory
family: interop
status: measured
probe: interop/ext_memory
sections:
hardware: any GPU for opaque-fd memory from cuMemCreate. Vulkan and D3D handles need those APIs; dma-buf needs a dma-buf exporter. Mipmapped arrays are not measured.
---

# cuImportExternalMemory, cuExternalMemoryGetMappedBuffer, cuExternalMemoryGetMappedMipmappedArray, cuDestroyExternalMemory

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/external_memory.md`.

## libmc design

- `mcl` tier: wrappers for `NV0000_CTRL_CMD_OS_UNIX_EXPORT_OBJECTS_TO_FD`, `GET_EXPORT_OBJECT_INFO` and `IMPORT_OBJECTS_FROM_FD` in `mc/driver/`, with the `UVM_CREATE_EXTERNAL_RANGE` and `UVM_MAP_EXTERNAL_ALLOCATION` calls already in `mcl_uvm_map_external`.
- `mc` tier: `mc_import_external_memory(ctx, &desc, &ext)` and `mc_external_memory_buffer(ctx, ext, offset, size, &ptr)`, with the same status for a bad fd as libcuda returns.
- Keep the `MC_VAS_UVM` address rule: the imported mapping's GPU address must equal the CPU address the range was created at (the Paper-F1 invariant in `CLAUDE.md`).

## Beyond libcuda

- idea: Check `IMPORT_OBJECT_TYPE` before mapping and return a precise
  error. libcuda's behaviour for a wrong type is not measured; none else
  verified.
