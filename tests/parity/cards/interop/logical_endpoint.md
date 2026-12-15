---
functions: cuLogicalEndpointCreate, cuLogicalEndpointDestroy, cuLogicalEndpointAddDevice, cuLogicalEndpointBindMem, cuLogicalEndpointBindAddr, cuLogicalEndpointUnbind, cuLogicalEndpointExport, cuLogicalEndpointImport, cuLogicalEndpointQuery, cuLogicalEndpointGetLimits, cuLogicalEndpointIdReserve, cuLogicalEndpointIdRelease
family: interop
status: designed
probe: none
sections:
hardware: fabric (NVLink/NVSwitch with an IMEX domain or fabric manager). Not in the pinned tree; no gate can be named yet.
---

# cuLogicalEndpointCreate and the logical endpoint family

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/logical_endpoint.md`.

## libmc design

- Defer. Build the fabric tier (`fabric_memory`, `multicast`, `imex`) on the pinned classes first. Then decide whether the logical endpoint API maps onto them, once its ABI is measured on a capable system.
- Tier: `mc` only. The raw calls belong in `mcl` once the ABI is known.

## Beyond libcuda

None: nothing is measured or designable from source.
