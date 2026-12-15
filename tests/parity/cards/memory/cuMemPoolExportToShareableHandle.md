---
functions: cuMemPoolExportToShareableHandle, cuMemPoolExportPointer
family: memory
status: parity
probe: memory/mem_pool
sections: cuMemPoolExport
also: memory/mem_pool_more, memory/mem_states, memory/mem_claims_pool
hardware: any (a second process is needed for the import side; see the import card); the device-1 case needs two GPUs
---

# cuMemPoolExportToShareableHandle

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolExportToShareableHandle.md`.

## libmc design

The export format is libcuda's, so the two libraries share pools, which is
parity rather than a gain. Measured both ways with `MEM_POOL_IMPORTER` naming
the other library's twin (`cuMemPoolImportFromShareableHandle/child`): libcuda
imported libmc's pool and pointers, libmc imported libcuda's, and each
importer read the exporter's `0x5a17c0de` and `0x5a17c0df`.

`mc_mem_pool_export(pool, flags, &fd)` (flags must be 0, as libcuda's) and `mc_mem_pool_export_pointer(ctx, p, &data)` in `mc/memory/pool/mempool.c`, over `mc__rm_attach_gpu_to_fd`, `mc__rm_export_objects` and `mc__rm_gpu_id` in `mc/driver/rm.c`. The fd, metadata, slots and export data are libcuda's, the serial counted as libcuda counts it; the GPU's id comes from one `NV2080_CTRL_CMD_GPU_GET_ID`, asked once per context. A pointer spanning chunks exports them in one call, as libcuda does.

## Beyond libcuda

- done `cuMemPoolExportToShareableHandle/posix-fd`: One RM call for the
  GPU's id where libcuda makes four, and none on the next pool's export.

## Differences

- intended `cuMemPoolExportToShareableHandle/posix-fd`: libmc asks the
  GPU's id with one `NV2080_CTRL_CMD_GPU_GET_ID`, kept for the context;
  libcuda asks four `NV0000` queries.
- quirk: every pointer export exports its chunk again, though the slot
  already holds it.
- intended `cuMemPoolExportToShareableHandle/max-64MiB`: a later pool's first
  export asks nothing in libmc, which keeps the GPU's id; libcuda asks its four
  queries again (`mem_pool_more`).
- intended: word 5 of the export data follows libcuda's rule, the memory
  block id of the pointer's last chunk plus one, in libmc's own block
  numbering; the probes print only that relation (the `/block` results), so
  they match.  Neither importer reads the word (a forged value imported the
  right chunk).
- intended `cuMemPoolExportToShareableHandle/device-1`: the first export in
  the device-1 context asks that GPU's id with one `NV2080_CTRL_CMD_GPU_GET_ID`,
  as `posix-fd` does; libcuda asks its four `NV0000` queries.
