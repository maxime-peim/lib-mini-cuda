---
functions: cuMemPoolSetAttribute
family: memory
status: parity
probe: memory/mem_pool_reuse
sections: cuMemPoolSetAttribute/, cross/
also: memory/mem_states, memory/mem_claims_pool, memory/mem_pool_reuse
hardware: any
---

# cuMemPoolSetAttribute

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolSetAttribute.md`.

## libmc design

`mc_mem_pool_set_attribute(pool, attr, value)` in `mc/memory/pool/mempool.c`. `mc_stream_synchronize` gives the pool's retired frees back and releases free chunks from its end while what remains is at least the threshold. The HIGH attributes accept only 0, which resets them. The twin matches libcuda in every section.

## Beyond libcuda

None: nothing.

## Differences

- gap `cuMemPoolSetAttribute/internal/off` (waits: module): the section's
  device-to-device copy is the twin's first, and loads libmc's copy kernel
  (a device block, its code and a 2 MiB staging block) in it
  (`memory/mem_claims_pool`); libcuda shows only the pool chunk.  Closes with
  the module family's code heap (`copy/cuMemcpyDtoD.md`).
