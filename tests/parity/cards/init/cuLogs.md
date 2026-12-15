---
functions: cuLogsRegisterCallback, cuLogsUnregisterCallback, cuLogsCurrent, cuLogsDumpToFile, cuLogsDumpToMemory
family: init
status: designed
probe: init/host_only
sections: cuLogs
hardware: any
---

# cuLogsRegisterCallback

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuLogs.md`.

## libmc design

Defer. `mc` has no log producer yet. When it does, the log is `mc`'s own ring,
written by the `mc` layer, with the same iterator shape.

## Beyond libcuda

None measured.
