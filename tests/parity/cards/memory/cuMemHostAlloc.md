---
functions: cuMemHostAlloc
family: memory
status: parity
probe: memory/mem_host
sections: cuMemHostAlloc/
also: memory/mem_claims_host, memory/mem_states
hardware: any
---

# cuMemHostAlloc

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemHostAlloc.md`.

## libmc design

`mc_malloc_host(ctx, n)` is the default path: a piece of a host block, as `cuMemAllocHost.md` describes. `mc_malloc_host_wc(ctx, n)` is the write-combined path: a piece of a write-combined block (`MC_BLOCK_HOST_WC`, `mc/memory/block.c`), made with libcuda's calls by `mc__rm_alloc_sysmem_block`. libmc has no `PORTABLE` or `DEVICEMAP` flags: its memory is the context's and always mapped, which is what libcuda gives for both (it reports `DEVICEMAP` on every block and drops `PORTABLE`, `cuMemHostGetFlags.md`), so the twin makes those allocations with `mc_malloc_host`. `mem_host` matches libcuda in every section.

## Beyond libcuda

- idea: A write-combined block costs 2 MiB of pinned memory for the first
  small request. The RM object can be any multiple of the page (see the open
  questions), so a block sized to the request would pin less for a process
  making one small write-combined allocation. libmc does not do this: it
  would change the placement the parity diff compares.
- idea: Measured on the A2 (driver release not recorded in the research
  card): a 64 KiB write-combined object works through `RM_ALLOC_MEMORY`
  (NVOS02). The `cuMemHostAlloc/writecombined` section makes one,
  `limit=0xffff`, `NV_OK`. Whether libcuda's form, `RM_ALLOC` with
  `NV_MEMORY_ALLOCATION_PARAMS`, also takes 64 KiB is not measured.

## Differences

None known.
