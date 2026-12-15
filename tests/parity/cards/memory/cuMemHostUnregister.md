---
functions: cuMemHostUnregister
family: memory
status: parity
probe: memory/mem_host
sections: cuMemHostUnregister/
also: memory/mem_claims_host, memory/mem_states
hardware: any
---

# cuMemHostUnregister

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemHostUnregister.md`.

## libmc design

`mc_host_unregister(ctx, ptr)` (`mc/memory/alloc.c:497`) makes the same two-call release as the libcuda path, measured as `cuMemHostUnregister/64KiB`: 2 calls for 2 calls, and the section diff reports them as the same. Keep it.

With no context it acts in the pointer's owner (`mc__ptr_index_owner`), as
libcuda's succeeds with no current context (`memory/mem_states`); a NULL
pointer is still `MC_OK` then, which libcuda was not measured on.

## Beyond libcuda

None. The release is already minimal.

## Differences

- intended `cuMemHostUnregister/default/64KiB` expects `CUDA_ERROR_HOST_MEMORY_NOT_REGISTERED`:
  the probe's `cuMemFreeHost` of this registration is refused by libcuda and
  made by libmc's `mc_free` (`cuMemFreeHost.md`), so libmc finds nothing left
  to unregister.
