---
functions: cuGetProcAddress, cuGetExportTable
family: init
status: designed
probe: init/host_only
sections: cuGetProcAddress/
hardware: any
---

# cuGetProcAddress

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuGetProcAddress.md`.

## libmc design

`mc` does not need a dynamic lookup: its entry points are static. Keep a
version gate for the features that need one, returning `MC_EUNSUPPORTED`
(`mc/include/mc/mc.h`, `mc_status_t`) rather than a symbol status. Do not reproduce the
export-table UUIDs; they are not public.

## Beyond libcuda

None.
