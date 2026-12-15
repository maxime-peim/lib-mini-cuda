---
functions: cuMemHostRegister
family: memory
status: parity
probe: memory/mem_host
sections: cuMemHostRegister/
also: memory/mem_claims_host, memory/mem_states
hardware: any
---

# cuMemHostRegister

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemHostRegister.md`.

## libmc design

`mc_host_register(ctx, ptr, n, flags)` (`mc/memory/alloc.c`) is the nearest call; it takes libcuda's flags and refuses them as libcuda does (READ_ONLY unsupported on the A2, IOMEMORY refused by RM, unknown bits). It describes the pages to RM with `mc__rm_alloc_os_descriptor`, the call `mc_malloc_host`'s host blocks make: on the context's GPU fd with no alloc fd, `COHERENCY=CACHED`. `mem_host.mc` makes libcuda's three calls for a 64 KiB buffer. Before the parity diff compared flags, it hid that libmc asked for `COHERENCY=WRITE_BACK` (`0x40005010`) and registered a fresh fd per call. It builds libcuda's segments with `mc_build_host_register_segments`: one range for a page-aligned buffer or one within a page, otherwise the two edge pages and the pages between. A segment whose base another live registration already holds is not created again, and is freed only by the last registration holding it (`segment_shared`, `tests/unit/mc_host_register_test.c`).

## Beyond libcuda

- idea: Registration is cheaper than allocation (no `mmap`, no copy), and it
  covers memory the caller already owns, including memory from another
  library. libcuda registers the whole buffer as one range. libmc may be
  able to do better: `UVM_MAP_EXTERNAL_ALLOCATION` takes an `offset` into
  the physical allocation (`uvm_ioctl.h:365`), so one registered buffer
  might be mapped in part or at more than one address. Not tested. Note that
  `UVM_MAP_EXTERNAL_ALLOCATION` requires the GPU VA to equal the CPU VA for
  libmc's anchored VA design (Paper F1 in `CLAUDE.md`), so the sub-range
  mapping must keep that rule.

## Differences

None.
