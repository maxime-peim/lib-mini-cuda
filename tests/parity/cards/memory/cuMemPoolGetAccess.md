---
functions: cuMemPoolGetAccess
family: memory
status: parity
probe: memory/mem_pool
also: memory/mem_edges, memory/mem_pool_peer, memory/mem_states, memory/mem_claims_pool
sections: cuMemPoolGetAccess/
hardware: any; another device's access needs two GPUs
---

# cuMemPoolGetAccess

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolGetAccess.md`.

## libmc design

`mc_mem_pool_get_access` in `mc/memory/pool/mempool.c`. The pool's own device
reads `MC_POINTER_ACCESS_READWRITE`, a device the pool granted the same, any
other visible device `MC_POINTER_ACCESS_NONE`. A host location reads
`MC_POINTER_ACCESS_NONE` with `MC_OK`, an ordinal past the visible GPUs or a
null location is `MC_EINVAL`, as libcuda returns (`probes/memory/mem_pool_peer`).

## Beyond libcuda

None.

## Differences

None.
