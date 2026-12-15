---
functions: cuPointerGetAttribute, cuPointerGetAttributes
family: memory
status: parity
probe: memory/mem_pointer
sections: cuPointerGetAttribute
also: memory/mem_edges, memory/mem_pointer_xctx, memory/mem_claims_pointer, memory/mem_states, memory/mem_claims_host
hardware: any
---

# cuPointerGetAttribute

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuPointerGetAttribute.md`.

## libmc design

`mc_pointer_get_attribute(ctx, ptr, attr, out)` and `mc_pointer_get_attributes(ctx, ptr, n, attrs, data)` in `mc/memory/pointer.c` (libmc `feat/alloc-parity`). `mc_pointer_attr_t` uses CUDA's attribute numbers. Every attribute is answered. Context is the `mc_ctx_t`, NULL for pool memory. Buffer and block ids come from one process-wide counter (`mc__next_id`): each allocation takes a buffer id when its slot is claimed, each device, pinned or managed block and each pool chunk an id when it is mapped, and a registration, being its own block, its own block id. Legacy-IPC and decompression capability are 1 for `mc_malloc_device` memory, the kind libcuda answers 1 for. A pool piece reads its pool, and the pool's handle types.

The answers come from the allocation table: the range from the slot's pointer and requested size; the mapping from the device block (`mc_block_t`), the registration's page span, or the allocation itself; RDMA capability and the P2P tokens from whether the block is registered with the P2P object, whose VA-space token `mc__p2p_init` now keeps. Refusals and batches follow the rules above; libcuda's `CUDA_ERROR_INVALID_VALUE` is `MC_EINVAL`. The device ordinal is the context's device index.

`ctx` may be another context, or `nullptr` for libcuda's no current context. A pointer the given context does not own is answered from the process's pointer index (`mc/memory/ptr_index.c`), whose record carries a snapshot of the owner's slot and block taken by `mc__pointer_snapshot` when the allocation is indexed and again when `mc_pointer_set_attribute` changes it, so `CONTEXT` and `DEVICE_ORDINAL` name the owner. With no context `DEVICE_POINTER` is `MC_ECONTEXT` (201, `CUDA_ERROR_INVALID_CONTEXT`) and writes nothing; every other attribute answers. A context's release drops its pointers from the index. libmc has no current or primary context, so a lookup can leave none and activates none.

Parity on 615.71.09, NVIDIA A2 as ordinal 0 with two GPUs visible, `parity check memory/mem_pointer_xctx`: all 8 results match. The lookup cost is flat as libcuda's: 77 to 96 ns from the owner and 83 to 92 ns from the other context with 10, 1000 or 10000 allocations in the owner (median of five runs of 100000, two runs, not compared), against libcuda's about 75 and 90 to 105 ns.

Parity on 615.71.09, GPU 60:00.0, `parity diff memory/mem_pointer`: every query section makes no driver call on either side, and their values agree, with addresses taken relative to each allocation, apart from the ids' numbers. `mem_edges`' pool readout prints the same on both sides.

## Beyond libcuda

None: libcuda's attributes already expose the block structure through mapping-base and mapping-size.

## Differences

- intended: buffer and memory-block ids are numbered by libmc's own counter,
  from 1; libcuda's count its internal allocations first (the first device
  allocation read `0x315` and block `0x2b`).  Which pointers share an id is
  the same.
