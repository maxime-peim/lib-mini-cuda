---
functions: cuMemHostGetDevicePointer
family: memory
status: parity
probe: memory/mem_host
sections: cuMemHostGetDevicePointer/
also: memory/mem_claims_host, memory/mem_states
hardware: any
---

# cuMemHostGetDevicePointer

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemHostGetDevicePointer.md`.

## libmc design

`mc_gpu_va(ctx, p, flags, &va)` (`mc/memory/alloc.c`) answers the same question for pinned and registered pointers of any context, flags 0 as libcuda's, with the same result (CPU VA = GPU VA on `MC_VAS_UVM`). The section is measured in `mem_host.mc` and the diff reports it as `same`.

## Beyond libcuda

None. `mc_gpu_va` looks the pointer up in the process-wide pointer index
(`mc__ptr_index_find`, `mc/memory/ptr_index.c`).

## Differences

None known.
