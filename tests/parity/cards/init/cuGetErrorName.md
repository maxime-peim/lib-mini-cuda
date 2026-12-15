---
functions: cuGetErrorName, cuGetErrorString
family: init
status: designed
probe: init/host_only
sections: cuGetErrorName/
hardware: any
---

# cuGetErrorName

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuGetErrorName.md`.

## libmc design

`mc` returns the names from its own table, generated from the same
`cuda.h`-derived list, so the strings agree with the names a caller sees.
The `mc_status_t` values (`mc/include/mc/mc.h` (`mc_status_t`)) map to the CUDA codes
where they correspond; the rest have no name in libcuda.

## Beyond libcuda

- idea: libmc can attach the failing call's name to the error, not only the
  code. The message text is what `mc` adds. Keep the libcuda strings for the
  codes that have them.
