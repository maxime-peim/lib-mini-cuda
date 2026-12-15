---
functions: cuMemHostGetFlags
family: memory
status: parity
probe: memory/mem_host
sections: cuMemHostGetFlags/
also: memory/mem_claims_host, memory/mem_edges, memory/mem_states
hardware: any
---

# cuMemHostGetFlags

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemHostGetFlags.md`.

## libmc design

`mc_host_get_flags(ctx, p, &flags)` (`mc/memory/alloc.c`) answers from the allocation table, with no driver call: `MC_HOST_DEVICEMAP` for every host, registered and managed pointer, with `MC_HOST_WRITECOMBINED` for a piece of a write-combined block, and `MC_EINVAL` for device memory, pool memory and unknown pointers. `mem_host` and `mem_edges` match libcuda in every section.

## Beyond libcuda

- idea: libcuda drops `PORTABLE`, so a program that tests the flag gets a
  wrong answer. libmc can keep the flag it was given and report it. That is
  a correctness improvement, not a performance one, and it costs nothing.

## Differences

- intended `cuMemHostGetFlags/registered-portable` expects `CUDA_SUCCESS flags 0x2`:
  libmc has no portable registration, so it never reports `PORTABLE`; libcuda
  reports it for memory registered with `CU_MEMHOSTREGISTER_PORTABLE`
  (`mem_edges`).
