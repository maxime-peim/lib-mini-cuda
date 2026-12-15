---
functions: cuPointerSetAttribute
family: memory
status: parity
probe: memory/mem_pointer
sections: cuPointerSetAttribute/
also: memory/mem_edges, memory/mem_claims_pointer, memory/mem_states
hardware: any
---

# cuPointerSetAttribute

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuPointerSetAttribute.md`.

## libmc design

`mc_pointer_set_attribute(ctx, p, MC_POINTER_ATTR_SYNC_MEMOPS, &v)` (`mc/memory/pointer.c`) stores the setting in the allocation's `mc_alloc_t`, and `mc_pointer_get_attribute` reads it, 0 until it is set or a single P2P tokens query succeeds, which sets it, as libcuda's does (`memory/mem_claims_pointer`, `p2p-tokens/device`: 0 before, 1 after; `mem_pointer`'s 1 for device and managed memory came from its tokens query just before). Every other attribute and an unknown pointer are `MC_EINVAL`. `mem_pointer` and `mem_edges` match libcuda in every section. libmc does not act on the setting: what it changes in a copy is not measured.

## Beyond libcuda

None measured. Whether libcuda's `SYNC_MEMOPS` changes copy behaviour is open (see below); if it does, libmc can make the setting real in the copy path.

## Differences

None known.
