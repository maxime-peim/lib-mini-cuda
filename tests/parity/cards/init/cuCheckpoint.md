---
functions: cuCheckpointProcessGetState, cuCheckpointProcessGetRestoreThreadId, cuCheckpointProcessLock, cuCheckpointProcessCheckpoint, cuCheckpointProcessRestore, cuCheckpointProcessUnlock, cuCheckpointOperationComplete
family: init
status: designed
probe: init/host_only
sections: cuCheckpoint
hardware: checkpoint support in the driver and kernel (not on this host)
---

# cuCheckpointProcessGetState

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCheckpoint.md`.

## libmc design

Defer. Checkpoint is process-level state that `mc`'s memory and channel
design would have to expose: every allocation (`MC_VAS_UVM`) and every
channel's state. Plan it after the allocation and channel cards are at parity.

## Beyond libcuda

None.
