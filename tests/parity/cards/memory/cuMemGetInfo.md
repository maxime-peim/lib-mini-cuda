---
functions: cuMemGetInfo
family: memory
status: parity
probe: memory/mem_info
sections: cuMemGetInfo/
also: memory/mem_states, memory/mem_claims_alloc
hardware: any
---

# cuMemGetInfo

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemGetInfo.md`.

## libmc design

`mc_mem_get_info(ctx, &free, &total)` in `mc/memory/meminfo.c` (libmc `feat/alloc-parity`):

- `mc_init_ex` calls `CARD_INFO` where libcuda does, after the version handshake and before the root client, and keeps the card's PCI domain, bus and slot.
- The first query asks `MEMACCT_GET_IMPL` (`mc__rm_memacct_impl`, behind the conftest probe `MC_NV_HAVE_MEMACCT_GET_IMPL`; no ioctl on a release without it). The answer is not used: the region exists only under `OS`, so reading the dmem files finds a limit exactly when one applies.
- Each query walks the dmem files, then asks `FB_GET_INFO_V2` with libcuda's list (`mc__rm_fb_heap`; `HEAP_RECLAIMABLE` behind `MC_NV_HAVE_FB_INFO_HEAP_RECLAIMABLE`), and clamps as libcuda does.

Parity: on 615.71.09, GPU 60:00.0, both sections make the same controls with byte-identical parameters. Total is equal; free differs by what each context holds at the time (10.25 MiB more for libcuda), which belongs to the context family.

- Under `FALLBACK`, libmc reports the heap's figures.
- A NULL `free` returns `MC_OK` with no query, as libcuda's
  (`memory/mem_states`). `total` is left alone: whether libcuda writes it then
  was not measured, nor what a NULL `total` returns (`MC_EINVAL` in libmc).

## Beyond libcuda

- done `tests/unit/mc_meminfo_test.c:test_dmem_walk`: The walk does not stop
  at the nearest `dmem.max`. libmc takes the smallest `dmem.max` and the
  smallest `dmem.max - dmem.current` over the process's cgroup and every
  ancestor, since the kernel enforces each of them. It agrees with libcuda
  whenever one level limits the card, and reports what the process can
  actually allocate when an ancestor is stricter (the last row above).
  Chosen by the maintainer; `tests/unit/mc_meminfo_test.c` covers the walk.

## Differences

- intended: free memory is 10.25 MiB higher in libmc: 15,647,899,648 bytes
  against libcuda's 15,637,151,744 in `memory/mem_info` (NVIDIA A2 at 60:00.0,
  615.71.09, 2026-12-11).  libcuda's first context backs its region of the
  first window with 14 VID objects (54 MiB); libmc reserves the same addresses
  but backs only the buffers it uses (`init/cuCtxCreate.md`).  A twin that
  asked for every feature, carriers and compute channels included, reported
  exactly libcuda's figure.
- intended: libmc applies the smallest `dmem.max` over the process's cgroup
  and every ancestor, where libcuda stops at the nearest one.
