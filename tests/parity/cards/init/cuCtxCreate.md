---
functions: cuCtxCreate, cuCtxDestroy
family: init
status: designed
probe: init/ctx_create
also: init/ctx_reuse
sections: cuCtxCreate/, create/, alloc/, host/, destroy/, stale/
hardware: any
---

# cuCtxCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCtxCreate.md`.

## libmc design

Decided (2026-12-09):

- Channel model: libcuda's. One graphics TSG of eight channels with
  `FERMI_CONTEXT_SHARE_A`, and two copy TSGs of four channels each, the
  streams sharing them (`cards/stream`, "The channel pool").
- Compute state at creation: libmc sends the methods it needs, with its own
  buffers. Which methods, and the sizes of its buffers, are open (below).
- Not copied, on purpose: libcuda's MME program, its trap handler and its
  uploaded data (`LOAD_INLINE_DATA`, `LOAD_MME_*`). Differences below.
- Controls absent from the open driver source are skipped and recorded with
  their raw ids: `0x20800145` (acquire) and `0x20800146` (release).
- The CE rule in `CLAUDE.md` (non-GRCE LCE, one copy engine per TSG and
  channel) stands; the engine ids above are libcuda's choice, not ours.
- Primary context: one per device, refcounted (`cuDevicePrimaryCtx.md`).

Not decided (open): the buffer sizes, including a local-memory buffer sized by
the stack limit (`cuCtxLimit.md` proposes lazy sizing); whether libmc sends `PERF_BOOST`, `SET_TIMESLICE`,
`CTXSW_PREEMPTION_MODE`, `PERF_CUDA_LIMIT` and `EXCEPTION_MASK`, and whether the
trap-handler methods are sent at all.  `GPFIFO_SCHEDULE` is sent on each TSG,
as libcuda does.

## Beyond libcuda

- idea: Lazy copy TSGs: libcuda creates both copy TSGs at creation. Not in
  the decided design (which keeps libcuda's model); the classes are ordinary
  `RM_ALLOC`, so a later copy TSG should be allowed. Untested.
- idea: Stack buffer lazily sized (proposed in `cuCtxLimit.md`; not
  decided).

## Differences

- gap `cuCtxCreate/first`: libmc builds libcuda's channel pool
  (`mc/channel/pool.c`): the graphics TSG with its share, eight 1024-entry
  channels with compute and copy objects, a copy TSG of four per asynchronous
  copy engine, one GPFIFO+USERD block with libcuda's slot layout, the
  pushbuffer and semaphore blocks, the error notifiers, UVM registration (the
  GR context-buffer size for graphics channels, nothing for copy channels) and
  each TSG's schedule.  Not issued yet: `FIFO_GET_CHANNELLIST`,
  `GET_CLASS_ENGINEID`, the per-TSG OS events, and the controls and objects
  after the channels.  The pushbuffer, semaphore and notifiers are allocated
  through libmc's sysmem path (`RM_ALLOC_MEMORY`), not `RM_ALLOC` with
  libcuda's attributes.  The twin asks for the features a libcuda program has
  (`PARITY_MC_FEATURES`), so the research paths' carriers and channels are not
  in its trace.
- intended `cuCtxCreate/first`: the twin's first context has one 2 MiB VID
  object, the pool's GPFIFO and USERD, against libcuda's 54 MiB of
  framebuffer (14 VID objects), 46 MiB of visible objects; the free memory
  each reports is compared in `memory/cuMemGetInfo`.  libmc leaves libcuda's context region, `0x7c00000` at the first window's
  start, empty on a board whose layout was measured (the NVIDIA A2, with UVM
  reaching pageable memory; `context_regions` in `mc/memory/block.c`), so the
  addresses after it match libcuda's and its memory is not spent.  On other
  boards the region is not measured and libmc leaves none.
- gap `cuCtxCreate/first`: libcuda has one exception to CPU VA = GPU VA, a registered host
  allocation (`h102`, CPU VA 0x7db75093d000, GPU VA 0x204200000). Every
  other OS descriptor and SYS object matches. Not decided whether libmc keeps it;
  libmc's own UVM host mappings follow Paper-F1 (`CLAUDE.md`).
- intended `cuCtxCreate/first`: libmc does not copy libcuda's MME program,
  trap handler or uploaded data (`LOAD_INLINE_DATA` 76,563 words, `LOAD_MME_*`);
  it sends the compute state it needs with its own buffers. The GPU work of
  this section is the reference (gVisor, `cuCtxCreate/first`).
- intended `cuCtxCreate/first`: libmc does not issue `0x20800145`
  (`AcquireComputeModeReservation` in the 615 generated code; no name in the
  open ctrl headers).
- intended `cuCtxDestroy/first`: libmc does not issue `0x20800146`
  (`ReleaseComputeModeReservation`), for the same reason.
- quirk `cuCtxDestroy/first`: `0x20800146` returns `NV_ERR_STATE_IN_USE` here,
  and `NV_OK` for `cuCtxDestroy/last` and `cuDevicePrimaryCtxRelease/last`.
- gap `alloc/`: a context made while the primary context is held. libcuda
  continues window 1 at 1 TiB past that context's own region, so its first
  1 MiB allocation is at `0x1000f800000` (`init/ctx_reuse`); libmc places a
  second context's device windows where the kernel chooses. Both give every
  context made after a destroy the same address, the destroyed one's.
- gap `host/`: the same context's first pinned host allocation, at
  `0x1000fa00000` in libcuda, the next window; in libmc where the kernel
  chooses, the same each cycle.
