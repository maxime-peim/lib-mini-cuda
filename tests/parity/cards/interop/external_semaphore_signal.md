---
functions: cuSignalExternalSemaphoresAsync, cuWaitExternalSemaphoresAsync
family: interop
status: designed
probe: none
sections:
hardware: an imported external semaphore (see external_semaphore) and a producer that can signal it. Not measurable on this host.
---

# cuSignalExternalSemaphoresAsync, cuWaitExternalSemaphoresAsync

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/external_semaphore_signal.md`.

## libmc design

- `mc` tier: `mc_signal_external_semaphores(ctx, stream, sems, params, n)` and the wait pair, implemented as a push of the fence write or wait onto the stream's GPFIFO, before the doorbell. This follows the submission order in `CLAUDE.md` (pushbuffer, GPFIFO entry, USERD GPPut, doorbell).
- Depends on the stream and fence design in the `stream` family.

## Beyond libcuda

None verified.
