---
functions: cuMemPoolSetAccess
family: memory
status: parity
probe: memory/mem_pool
also: memory/mem_pool_peer, memory/mem_pool_peer_both, memory/mem_states, memory/mem_claims_pool
sections: cuMemPoolSetAccess/, cuMemcpyDtoHAsync/peer-reads-pool
hardware: any; another device's access needs two GPUs
---

# cuMemPoolSetAccess

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolSetAccess.md`.

## libmc design

`mc_mem_pool_set_access` in `mc/memory/pool/mempool.c` takes an array of
`mc_mem_access_desc_t`, as `cuMemPoolSetAccess` does. Every descriptor is
checked before any applies: a host location is `MC_EUNSUPPORTED`, a device
ordinal past the visible GPUs `MC_EDEVICE`, `MC_POINTER_ACCESS_READ`
`MC_EUNSUPPORTED`, `MC_POINTER_ACCESS_NONE` for the pool's own device
`MC_EDEVICE`, an unknown flag `MC_EINVAL`. Then the descriptors apply in
order; read-write for the pool's own device changes nothing.

Granting another GPU read-write maps each chunk for it, oldest first, after
a link between the two GPUs (`mc__gpu_peer_link` in `mc/gpu/acquire.c`): the
peer's VA space registered with UVM unless a context or another link holds
it, an `NV50_P2P` object on the process client, then `UVM_ENABLE_PEER_ACCESS`.
The link is per unordered GPU pair, as UVM's peer access is, and counted by
the pools granting across it in either direction, so a second pool's grant,
or a pool on the peer granting back, only maps (`probes/memory/mem_pool_peer_both`). Growth maps each new chunk for the owner,
then for every granted peer. Revoking unmaps the peer's mappings; the last
pool's revoke or destroy disables peer access, frees the `NV50_P2P` object
and unregisters the peer's VA space if no context holds it. All of it is
libcuda's order, measured with `probes/memory/mem_pool_peer`.

The granted GPU's context reads the pool's memory as libcuda's does: a copy
finds a pointer of another context through the process's pointer index
(`mc/memory/ptr_index.c`, a lock-free radix tree after jemalloc's `rtree`), as
libcuda finds one from any context (`probes/memory/mem_pointer_xctx`).

## Beyond libcuda

None.

## Differences

None.
