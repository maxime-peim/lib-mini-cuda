# vmm: virtual memory management

libcuda's side of this family (what libcuda does, measured) is libcuda-research's `cards/vmm/README.md`.

## Proposed libmc VMM API

New header `mc/include/mc/mc_vmm.h`. Validation and the handle, range and mapping tables
live in `mc`; the ioctls go through `mcl`.

```c
mc_status_t mc_vmm_granularity(mc_ctx_t *ctx, const mc_vmm_prop_t *prop, mc_vmm_gran_t option, size_t *out);
mc_status_t mc_vmm_handle_create(mc_ctx_t *ctx, size_t size, const mc_vmm_prop_t *prop, mc_vmm_handle_t *out);
mc_status_t mc_vmm_handle_release(mc_ctx_t *ctx, mc_vmm_handle_t h);
mc_status_t mc_vmm_handle_props(mc_ctx_t *ctx, mc_vmm_handle_t h, mc_vmm_prop_t *out);
mc_status_t mc_vmm_reserve(mc_ctx_t *ctx, size_t size, size_t align, mc_vmm_va_t hint, mc_vmm_va_t *out);
mc_status_t mc_vmm_address_free(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size);
mc_status_t mc_vmm_map(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size, size_t offset, mc_vmm_handle_t h);
mc_status_t mc_vmm_unmap(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size);
mc_status_t mc_vmm_set_access(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size, mc_vmm_access_t access, unsigned gpu);
mc_status_t mc_vmm_get_access(mc_ctx_t *ctx, mc_vmm_va_t va, mc_vmm_access_t *out);
mc_status_t mc_vmm_export(mc_ctx_t *ctx, mc_vmm_handle_t h, mc_vmm_handle_type_t type, int *fd);
mc_status_t mc_vmm_import(mc_ctx_t *ctx, mc_vmm_handle_type_t type, int fd, mc_vmm_handle_t *out);
mc_status_t mc_vmm_retain_by_addr(mc_ctx_t *ctx, mc_vmm_va_t addr, mc_vmm_handle_t *out);
mc_status_t mc_vmm_export_range(mc_ctx_t *ctx, mc_vmm_va_t va, size_t size, int *fd);
```

The signatures are a sketch. `mc_status_t` and `mc_ctx_t` are the existing types.

Feature flags for `mc_feature_t` (`mc/include/mc/mc_types.h`, `MC_FEAT_COUNT` is 3 today):

- `MC_FEAT_VMM`: the basic lifecycle (`VIRTUAL_MEMORY_MANAGEMENT_SUPPORTED`).
- `MC_FEAT_VMM_POSIX_FD`: POSIX fd export and import.
- `MC_FEAT_VMM_FABRIC`: fabric handles (IMEX).
- `MC_FEAT_VMM_COMPRESSION`: compressible handles.
- `MC_FEAT_VMM_RDMA`: the GPUDirect RDMA flag.
- `MC_FEAT_VMM_HOST`: host-location handles.
- `MC_FEAT_SPARSE_ARRAY`: sparse arrays and `mc_vmm_array_map`.
- `MC_FEAT_MULTICAST`: switch multicast. Owned by the interop family, listed here only so the gate is named.

## mcl versus mc

- **mcl** (already in `mc/include/mc/mcl.h`): the raw calls. `mcl_rm_alloc` (`:121`),
  `mcl_rm_free` (`:123`), `mcl_rm_control` (`:126`), `mcl_ioctl` (`:62`),
  `mcl_uvm_map_external` with `offset` (`:213`), `mcl_uvm_unmap_external` with `base` and
  `length` (`:205`). Nothing new is needed for the lifecycle except the dma-buf struct
  and the `EXPORT_OBJECTS_TO_FD` and `IMPORT_OBJECTS_FROM_FD` params.
- **mc**: validation before any ioctl, the handle, range and mapping tables, reference
  counts, pending-free state, and error rollback. Nothing in `mc` may skip a check that
  libcuda makes.

## Implementation plan

Ordered so each step has a probe to check it against.

1. Feature flags, `mc_vmm.h` skeleton, `mc_vmm_granularity` and `mc_vmm_handle_props`
   (no driver call). Check: the granularity matches `probes/vmm/lifecycle`.
2. `mc_vmm_handle_create` and `mc_vmm_handle_release` through `mcl_rm_alloc` and
   `mcl_rm_free`, with the refcount and pending-free state. Check: a libmc twin of
   `lifecycle`'s create and release sections, diffed with `./parity diff`.
3. `mc_vmm_reserve` and `mc_vmm_address_free` from the anchored VA pool that the
   `cuMemAlloc` plan defines. Check: the addresses match `cuMemAddressReserve`'s window.
4. `mc_vmm_map`, `mc_vmm_set_access`, `mc_vmm_unmap` through `mcl_uvm_map_external` and
   `mcl_uvm_unmap_external`. First the whole-handle case, which must match libcuda's two
   calls. Then the sub-range case, which is beyond libcuda and needs a libmc-only probe
   (`cuMemMap` open question).
5. `mc_vmm_get_access`, read-only access (the `perGpuAttributes` field is the open point).
6. `mc_vmm_export` and `mc_vmm_import` over POSIX fd. Then a cross-process probe.
7. `mc_vmm_retain_by_addr` and `mc_vmm_export_range`.
8. `mc_vmm_array_map` for sparse arrays, after the copy family creates sparse arrays and
   the `cuMemMapArrayAsync` refusal is explained.
9. Gated features: compression read-back, RDMA, host location, then fabric and multicast
   on hardware that has them.
