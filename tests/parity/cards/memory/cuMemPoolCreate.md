---
functions: cuMemPoolCreate
family: memory
status: parity
probe: memory/mem_pool
sections: cuMemPoolCreate/
also: memory/mem_pool_edges, memory/mem_states, memory/mem_claims_pool, memory/mem_pool_more
hardware: any
---

# cuMemPoolCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolCreate.md`.

## libmc design

`mc_mem_pool_create(ctx, props)` in `mc/memory/pool/mempool.c`, with `mc_mem_pool_props_t` holding the handle type and `max_size` of `CUmemPoolProps`; the location is the context's device. The range is sized as libcuda sizes it, `max_size` rounded up to whole chunks, and goes after the last range of the newest reservation it fits in, else in the first device window, libcuda's oldest reservation, after its last occupied slot, else in a new reservation after the newest, as libcuda places them; a destroyed last range gives its room back. The device's memory is asked of RM once per context and kept.

- A hole before a reservation's last range is not reused.

## Beyond libcuda

None measured. `max_size` already bounds what the pool may hold in both libraries (`cuMemAllocFromPoolAsync.md`).

## Differences

- gap `cuMemPoolCreate/state/no_ctx`: with no current context libcuda
  creates the pool on the device its properties name (`memory/mem_states`);
  libmc's pool belongs to a context, and `mc_mem_pool_create` with none
  returns `MC_ECONTEXT`.
- quirk: a range goes after the last range of the newest reservation with
  room for it, even where an older reservation has room too.

- gap `cuMemPoolCreate/props/device-1`: libmc's pool reservation asks for the
  address device 0's pool holds and reserves again elsewhere; libcuda's first
  reservation for device 1 is placed (`memory/mem_claims_pool`).  The
  identity fields of that pool match (`cuMemPoolCreate/props/device-1/fields`).
- gap `cuMemPoolCreate/host`: host pools, which libmc lacks.
- gap `cuMemPoolCreate/host-numa`: host-NUMA pools, which libmc lacks.
- gap `cuMemPoolCreate/host-numa-current`: the same, for the current node.
- gap `cuMemPoolCreate/access/host`: a host pool's access.
- gap `cuMemPoolCreate/access/host-numa`: a host-NUMA pool's access.
- gap `cuMemPoolCreate/fabric`: libmc names no fabric handle type.
- gap `cuMemPoolCreate/managed/`: libmc has no managed pools.
