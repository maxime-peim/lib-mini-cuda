---
functions: cuMemcpyBatchAsync
family: copy
status: designed
probe: copy/memcpy_batch
sections: cuMemcpyBatchAsync
hardware: any
---

# cuMemcpyBatchAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyBatchAsync.md`.

## libmc design

libmc has no batch API. The design is a loop of single copies on one stream, which is the batch's required ordering: copies within a batch are unordered, so a sequential loop is a valid schedule. Attributes map to the per-copy source access order: `CU_MEMCPY_SRC_ACCESS_ORDER_STREAM` is the ordinary path; the other two need a host-side wait that libmc already has in `mc__channel_wait`.

## Beyond libcuda

- idea: If the trace shows one GPFIFO entry per batch, libmc can match it
  with one doorbell. If it shows one per copy, libmc can coalesce the copies
  into one pushbuffer. Both need the pushbuffer capture first.
