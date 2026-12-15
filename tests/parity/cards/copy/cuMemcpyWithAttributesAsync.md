---
functions: cuMemcpyWithAttributesAsync
family: copy
status: designed
probe: copy/memcpy_batch
sections: cuMemcpyWithAttributesAsync
hardware: any
---

# cuMemcpyWithAttributesAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyWithAttributesAsync.md`.

## libmc design

A single copy with `CU_MEMCPY_SRC_ACCESS_ORDER_STREAM` is `mc_memcpy_async`. The `DURING_API_CALL` order needs a wait before return, which `mc__channel_wait` already provides. `ANY` needs the source to stay valid after return, so libmc would have to keep it referenced; that is the one attribute that changes the library's contract.

## Beyond libcuda

- idea: `PREFER_OVERLAP_WITH_COMPUTE` is a hint. libmc can honour it by
  putting the copy on the copy engine of a stream that has no kernel queued,
  which it already does for the default stream.
