---
functions: cuMemRangeGetAttribute, cuMemRangeGetAttributes
family: memory
status: parity
probe: memory/mem_advise
sections: cuMemRangeGetAttribute
also: memory/mem_claims_managed, memory/mem_states, memory/mem_managed
hardware: any
---

# cuMemRangeGetAttribute

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemRangeGetAttribute.md`.

## libmc design

`mc_mem_range_get_attribute` and `mc_mem_range_get_attributes` in `mc/memory/advise.c`, with `mc_mem_range_attr_t` numbered as CUDA's. They read the advice bytes `mc_mem_advise` records per page of the managed block (`cuMemAdvise.md`), AND them over the range, and apply the rules above; no driver call. The batch is the single query per attribute. The advice attributes match libcuda in `mem_advise.mc.c`. The last prefetch is recorded per page by `mc_mem_prefetch` (`cuMemPrefetchAsync.md`), and the twin `mem_prefetch.mc.c` reads the same values as libcuda.

- A free clears the last prefetch of the pages it resets, as it clears the advice.

## Beyond libcuda

None: nothing to gain over libcuda beyond keeping the answer in libmc's own
record; libcuda already does that.

## Differences

None known.
