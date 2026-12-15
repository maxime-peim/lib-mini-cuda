---
functions: cuMemAllocPitch
family: memory
status: parity
probe: memory/mem_info
sections: cuMemAllocPitch/
also: memory/mem_edges, memory/mem_states, memory/mem_claims_alloc
hardware: any
---

# cuMemAllocPitch

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemAllocPitch.md`.

## libmc design

`mc_malloc_pitch(ctx, width, height, elem_size, &pitch, &ptr)` (`mc/memory/alloc.c`) checks the element size and the dimensions as libcuda does, rounds the width up to 512 (`PITCH_ALIGN`), and makes one `mc_malloc_device` of `pitch * height`, refusing a size that overflows. `mem_info` and `mem_edges` match libcuda in every section, pitches included.

## Beyond libcuda

- idea: libcuda's pitch rule is fixed, but the caller could ask for a
  smaller pitch when rows are short. A 2D copy with the pitch matching the
  row length (no pad) is possible through the copy engine. libmc can offer
  the unpadded layout as `mc_malloc_pitch(..., MC_PITCH_EXACT)` for callers
  that copy row by row, with the padding removed. Measured only as an idea;
  the copy path does not yet take a pitch.

## Differences

- gap `cuMemAllocPitch/out-of-memory`: as `cuMemAlloc/out-of-memory`
  (`cuMemAlloc.md`), and libcuda's window is the size rounded up to 512 MiB
  (`memory/mem_alloc_large`: 39.06 GiB keeps 39.5 GiB) where libmc's is the
  size itself.
