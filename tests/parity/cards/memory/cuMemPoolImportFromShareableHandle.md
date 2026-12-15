---
functions: cuMemPoolImportFromShareableHandle, cuMemPoolImportPointer
family: memory
status: parity
probe: memory/mem_pool
sections: cuMemPoolImport, cuMemFreeAsync/imported, cuStreamSynchronize/imported-free
also: memory/mem_pool_edges, memory/mem_pool_import_size, memory/mem_states, memory/mem_claims_pool
hardware: any; the cross-process import is mem_pool_import_size's child, the twin run again
---

# cuMemPoolImportFromShareableHandle

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemPoolImportFromShareableHandle.md`.

## libmc design

`mc_mem_pool_import(ctx, fd, flags, &pool)` (flags must be 0, as libcuda's) and `mc_mem_pool_import_pointer(pool, &data)` in `mc/memory/pool/mempool_share.c`, over `mc__rm_export_object_info` and `mc__rm_import_objects`. The pool keeps a `dup` of the fd; a pool imported already is given back. Export data whose pid, serial or stamp is not the pool's is refused. A pointer's chunks are imported as libcuda imports them: nothing for a held chunk or a span imported before, else the whole span in one call, chunk by chunk mapped or checked as a duplicate and freed (`mc__rm_objects_are_duplicates`); the pool remembers the spans of several chunks it imported. Export data of size 0 is taken as libcuda takes it: `MC_EILLEGAL_STATE` while the same pointer's import stands, `MC_EUNSUPPORTED` unless another import holds its chunk, else a pointer whose free, and that of any later import of it, fails `MC_EINVAL`. The free does not check the size. An imported pool's chunks are released like a created pool's; it cannot be allocated from.

## Beyond libcuda

None: interoperation with libcuda in both directions is parity
(`cuMemPoolExportToShareableHandle.md`, libmc design).

## Differences

- gap `cuMemPoolImportFromShareableHandle/state/no_ctx`: with no current
  context libcuda still asks RM about the fd
  (`NV0000_CTRL_CMD_OS_UNIX_GET_EXPORT_OBJECT_INFO`), and RM's refusal of fd -1
  comes back as `CUDA_ERROR_UNKNOWN` (`memory/mem_states`).  `mc_mem_pool_import`
  refuses a negative fd itself, with `MC_EINVAL`, and needs a context.  What
  libcuda returns for fd -1 with a context was not measured.
- intended `cuMemPoolImportPointer/size/16MiB`: libmc maps the refused chunk
  once; libcuda tries the refused map four times, unmapping between
  (`mem_pool_edges`).  Both return `CUDA_ERROR_INVALID_VALUE`.
- gap `cuMemPoolImportFromShareableHandle/max-80MiB`: libcuda places the
  192 MiB import after the 80 MiB exporter, in the room left in the host-NUMA
  default pool's reservation (`memory/mem_claims_pool`, 0x88ae000000), so it
  reserves nothing; libmc has no host pools, so no reservation has room, and
  it reserves 512 MiB.
