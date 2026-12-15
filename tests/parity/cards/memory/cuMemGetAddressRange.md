---
functions: cuMemGetAddressRange
family: memory
status: parity
probe: memory/mem_range
sections: cuMemGetAddressRange/
also: memory/mem_states
hardware: any
---

# cuMemGetAddressRange

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemGetAddressRange.md`.

## libmc design

`mc_mem_get_address_range(ctx, ptr, &base, &size)` in `mc/memory/alloc.c` (libmc `feat/alloc-parity`). It finds the allocation table slot containing `ptr`, refuses it when the offset is at or past `requested` (the slot's `size` may be page-rounded, for copies), and returns the slot's pointer and `requested`. A pointer no allocation holds is `MC_ENOTFOUND` (libcuda's `CUDA_ERROR_NOT_FOUND`), with both outputs zeroed; either output may be NULL.

Parity: `parity diff memory/mem_range` on 615.71.09 reports every section the same, `managed/interior` included since `mc_malloc_managed` exists.

## Beyond libcuda

None. The table already holds every answer.

## Differences

