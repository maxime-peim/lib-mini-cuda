---
functions: cuEventCreate
family: stream
status: parity
probe: stream/event
also: stream/stream_states, stream/stream_claims
sections: cuEventCreate
hardware: any
---

# cuEventCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuEventCreate.md`.

## libmc design

`MC_EVENT_INTERPROCESS` without `MC_EVENT_DISABLE_TIMING` is `MC_EINVAL`, as libcuda's `CUDA_ERROR_INVALID_VALUE` (`stream/stream_claims`, `cuEventCreate/interprocess_alone`); with it, libmc has no IPC (`MC_EUNSUPPORTED`).

`mc_event_create` takes the flags of CUevent_flags. DEFAULT and BLOCKING_SYNC make a timed event (a slot in the timing block, `mc__timing_slot_alloc`); DISABLE_TIMING makes an event with no slot, whose record does no GPU work. INTERPROCESS is MC_EUNSUPPORTED. No flag makes a driver call. BLOCKING_SYNC is accepted and libmc's synchronize spins: a gap in CPU use, not in status. libcuda's waiter sleeps (on the A2 the blocking-sync synchronize takes 1.82 ms wall and 0.22 ms CPU, `measured: A2 615.71.09; varies with the host`). The probe prints whether the wait spun or yielded (`cuEventSynchronize/blocking_sync/cpu`), a gap on `cuEventSynchronize.md`. Flags outside the four are MC_EINVAL, as libcuda's (measured: `cuEventCreate/unknown_flag`).

## Differences

- gap `cuEventCreate/interprocess` (waits: interop): libcuda creates an 80 KiB OS-descriptor allocation and maps it through UVM (`cuIpcGetEventHandle`'s
  event); libmc has no interprocess events and refuses the flag with MC_EUNSUPPORTED.
- gap `cuEventCreate/default/first`: libmc maps its 2 MiB timestamp block (an RM sysmem block and its UVM pair, `mc__timing_init`) at the first timed event, so that call makes driver calls. libcuda's first event in this probe makes none, so libcuda keeps its event timestamps somewhere this probe does not decode.

## Beyond libcuda

None.
