---
functions: cuProfilerInitialize, cuProfilerStart, cuProfilerStop
family: init
status: designed
probe: init/host_only
sections: cuProfiler
hardware: any
---

# cuProfilerInitialize

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuProfiler.md`.

## libmc design

Host only. `mc` should expose start and stop as no-ops when no profiler is
attached, and leave the attached path to CUPTI.

## Beyond libcuda

None.
