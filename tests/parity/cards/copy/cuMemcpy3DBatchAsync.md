---
functions: cuMemcpy3DBatchAsync
family: copy
status: designed
probe: copy/memcpy_batch
sections: cuMemcpy3DBatchAsync
hardware: any
---

# cuMemcpy3DBatchAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpy3DBatchAsync.md`.

## libmc design

libmc has no batch API. The design is a loop of single copies on one stream, which is the batch's required ordering: copies within a batch are unordered, so a sequential loop is a valid schedule. Attributes map to the per-copy source access order: `CU_MEMCPY_SRC_ACCESS_ORDER_STREAM` is the ordinary path; the other two need a host-side wait that libmc already has in `mc__channel_wait`.

Pointer operands map to the 2D writer. Array operands need the array path first.

## Beyond libcuda

None until the batch submission is known.
