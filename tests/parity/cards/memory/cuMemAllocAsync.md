---
functions: cuMemAllocAsync
family: memory
status: parity
probe: memory/mem_pool_reuse
sections: cuMemAllocAsync/
also: memory/mem_claims_pointer, memory/mem_states
hardware: any
---

# cuMemAllocAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemAllocAsync.md`.

## libmc design

`mc_malloc_async(ctx, n, stream)` in `mc/stream/pool.c`. The pool's units are a bitmap over its chunks; a freed piece is pending, tagged with its stream and the point its channel had reached, until its stream is synchronized. An allocation for a stream first looks in its own pending pieces, then skips the pending pieces it may not reuse (another stream's, unless the stream waited on an event at or after the free, or, with opportunistic reuse, the free has retired), takes the first fit, else grows the pool by the chunks the free run at its end lacks. Pool pieces go in the allocation table, so `mc_free`, `mc_gpu_va` and the pointer attributes take them.

The free markers are libcuda's: the first stream-ordered allocation or free makes the 2 MiB block in libmc's VA pool with the write-combined host block's calls, cached (`mc__rm_alloc_sysmem_block`), slots are handed out and recycled as libcuda's, and `mc__stream_begin` writes the pending release, a host semaphore release with wait-for-idle, at the start of the stream's next segment. libmc decides a free has run from its channel's semaphore, which gives libcuda's reuse in every measured case. When the pool cannot grow and `REUSE_ALLOW_INTERNAL_DEPENDENCIES` is set, the allocation takes the first fit over every unit not in use, other streams' pending frees included, and owes the allocating stream a wait for each (`mc__stream_owe`); `mc__stream_begin` acquires them at the start of its next submission. The twin matches libcuda in every allocation section, `internal/` included.

## Beyond libcuda

None yet: parity first. Past the slot page's last stream (4096 streams,
`MARKS_SLOTS` in `mc/stream/mempool_marks.c`) libmc refuses the allocation;
that is a libmc limit, not a gain, and libcuda's own limit is not measured.

## Differences

- intended: under an internal dependency libmc's next work acquires the
  freeing stream's channel semaphore at the free's point, as its events do;
  libcuda acquires the event-pool cell the freeing work releases
  (`mem_pool_track`, `internal/work-f`, under `--gvisor`).
- quirk: libcuda makes an internal dependency only once the pool cannot
  grow.
- intended: libmc releases a stream's free markers with a host semaphore
  release on whichever channel runs the stream's next work; libcuda's, seen
  only ahead of its kernel copies, is a compute-class release.
- intended: libmc decides that a free has run from its channel's
  semaphore; libcuda's allocation also reads the freeing stream's marker
  slot.

- intended `cuMemAllocAsync/default-pool/device1`: a stream's channels are
  made at its first work, so the device-1 stream's first allocation brings
  them up in the section (`memory/mem_claims_pointer`); libcuda's were made
  before it.
