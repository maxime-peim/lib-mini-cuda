---
functions: cuMemBatchDecompressAsync
family: memory
status: designed
probe: memory/mem_managed
sections: cuMemBatchDecompressAsync/
also: memory/mem_states
hardware: hardware decompression engine (not measured with a real batch; the empty-batch call returns CUDA_ERROR_NOT_SUPPORTED on the A2)
---

# cuMemBatchDecompressAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemBatchDecompressAsync.md`.

## libmc design

No libmc design yet. It would be `mc_decompress_batch(ctx, stream, params, n)` once `mc_feature_supported` has a flag for the hardware engine. Without the engine, the caller decompresses in software and libmc does nothing.

## Beyond libcuda

None: nothing to beat until the engine is measured. libcuda's limit here is
the hardware, not its own choice.
