---
functions: cuDriverGetGpuCodeIsaVersion
family: init
status: designed
probe: init/host_only
sections: cuDriverGetGpuCodeIsaVersion/
hardware: any
---

# cuDriverGetGpuCodeIsaVersion

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuDriverGetGpuCodeIsaVersion.md`.

## libmc design

Not needed as a public entry point: libmc selects the cubin from
`mc_arch` (the architecture descriptor in `mc/arch/`). Expose the ISA through
the device descriptor if a caller asks.

## Beyond libcuda

None.
