---
functions: cuMemGetDefaultMemPool
family: memory
status: parity
probe: memory/mem_pool_reuse
sections: cuMemGetDefaultMemPool/
also: memory/mem_states, memory/mem_claims_pool
hardware: any
---

# cuMemGetDefaultMemPool

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemGetDefaultMemPool.md`.

## libmc design

`mc_device_mem_pool(ctx)` in `mc/memory/pool/mempool.c`, made on first use: the accounting query if the context has not asked it, the reservation at `0x320000000` (anywhere if taken), the range. The device's memory comes from the `NV2080_CTRL_CMD_FB_GET_INFO_V2` that `mc_init` makes bringing the device up, as libcuda's context creation does, so `first` makes libcuda's calls.

## Beyond libcuda

None: the range is a reservation, not memory.

## Differences

- gap `cuMemGetDefaultMemPool/state/no_ctx`: libcuda answers for the location
  it is given, with no current context (`memory/mem_states`);
  `mc_device_mem_pool` finds the pool through a context, and with none returns
  `MC_ECONTEXT`.

- gap `cuMemGetDefaultMemPool/loc/`: `mc_device_mem_pool` takes a context, not
  a location; libcuda answers for the host and host-NUMA locations too
  (`memory/mem_claims_pool`).  Host pools are not in libmc yet.
- gap `cuMemGetDefaultMemPool/managed/`: libmc has no managed pools.
- gap `cuMemGetDefaultMemPool/other/`: the other location and type pairs,
  which libmc cannot name.
- gap `cuMemGetDefaultMemPool/device-99`: no device argument to refuse.
- gap `cuMemGetDefaultMemPool/host-numa-1`: no host-NUMA pools.
