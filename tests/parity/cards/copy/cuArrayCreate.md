---
functions: cuArrayCreate
family: copy
status: designed
probe: copy/array
sections: cuArrayCreate
hardware: any
---

# cuArrayCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuArrayCreate.md`.

## libmc design

`mcl_rm_alloc` already makes the memory object (`mc/driver/mcl.c:162`) and `mcl_uvm_map_external` the range (`mc/include/mc/mcl.h:217`). The new piece is the block-linear attribute set and a sub-allocator for arrays, placed in `mc/memory/array.c`. The 2 MiB block matches `cuMemAlloc`'s, so the two can share one allocator.

## Beyond libcuda

- idea: Arrays are rounded to 2 MiB. For many small arrays libmc can use 64
  KiB pages, as `cuMemAlloc`'s open question suggests. A 1 MiB array is the
  case where the saving is real.
