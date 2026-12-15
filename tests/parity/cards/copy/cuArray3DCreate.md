---
functions: cuArray3DCreate
family: copy
status: designed
probe: copy/array
sections: cuArray3DCreate
hardware: any
---

# cuArray3DCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuArray3DCreate.md`.

## libmc design

`mcl_rm_alloc` already makes the memory object (`mc/driver/mcl.c:162`) and `mcl_uvm_map_external` the range (`mc/include/mc/mcl.h:217`). The new piece is the block-linear attribute set and a sub-allocator for arrays, placed in `mc/memory/array.c`. The 2 MiB block matches `cuMemAlloc`'s, so the two can share one allocator.

The 1D form is a 3D descriptor with zero height and depth, so one code path serves 1D to 3D.

## Beyond libcuda

- idea: The 1D width cap is the device's texture limit. libmc can validate
  it in userspace with the same attribute, before any allocation.
