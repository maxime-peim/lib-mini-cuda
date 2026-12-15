# init family

libcuda's side of this family (what libcuda does, measured) is libcuda-research's `cards/init/README.md`.

## libmc architecture (decided)

**`mcl` (raw driver calls).** The calls exist: `mcl_rm_alloc`, `mcl_rm_control`,
`mcl_rm_free`, `mcl_uvm_map_external`, `mcl_uvm_unmap_external`
(`mc/include/mc/mcl.h`). The state queries are ordinary `mcl_rm_control` calls.
Controls absent from the open driver source are skipped and recorded with their
raw ids: `0x20800145` and `0x20800146` (compute-mode reservation), the `0x2080 9xxx`
and `0x2080 axxx` set of `cuDeviceGetProperties`, `0x20810108`, `0x20808159` and
`0x20808162`.

**`mc` (libcuda-equivalent behaviour).**

- `mc_driver_init` and the device table (`cuInit.md`): every GPU, ordinal
  order, honoring `CUDA_VISIBLE_DEVICES` and `CUDA_DEVICE_ORDER`.
- Primary context per device, refcounted; `mc_init` a wrapper over device 0
  (`cuDevicePrimaryCtx.md`).
- Context construction in `mc/context/context.c` and `mc/channel/channel.c` with the
  libcuda channel model. The CE rule in `CLAUDE.md` (non-GRCE LCE, one copy engine
  per TSG and channel) stands.
- A thread-local current-context stack and the context property and cache
  stores in `mc/context/context.c`.
- SM resources: a pure function over the SM map, in `mc/channel/engine.c` or a new
  `mc/gpu/smres.c`, used by green contexts.
- Error names and strings: a table generated from `cuda.h`, returning libcuda's
  names for the codes that have them (`mc/include/mc/mc.h`, `mc_status_t`).
- Logs, profiler and coredump: no `mc` producer yet; defer until a fault or a
  profiler path exists in `mc`.

## Feature gates

| Feature | Needed | Gate |
|---|---|---|
| green contexts | SM partitioning; the A2 creates them | none yet; `MC_FEAT_COMPUTE_LAUNCH` covers launch |
| fabric cliques, cluster UUID | NVLink fabric (H100 SXM / NVSwitch, or IMEX) | add `MC_FEAT_FABRIC` (not in `mc/include/mc/mc.h`) |
| NvSciSync attribute list | NvSciSync host library | add `MC_FEAT_NVSCI` when needed |
| LUID | Windows | `MC_EUNSUPPORTED` on Linux |
| checkpoint | driver and kernel process-checkpoint support | add `MC_FEAT_CHECKPOINT`; probe with a real pid |
| coredump | driver dump support, a faulting context | defer |
| host and peer atomics | the value differs per part (the A2 reports 0) | read the attribute; no flag |
| Ampere channel and compute classes | GA10x / Ada; Hopper uses other classes | `MC_FEAT_COMPUTE_LAUNCH`; class chosen per architecture |

Verify the fabric and checkpoint calls on the hardware that has them, by extending
`init/device_props` and `init/host_only`.

## Implementation plan (ordered)

1. **`mc_driver_init` and the device table.** Enumeration and attribute table,
   from the state queries above. Test: `init/device_query` and `init/device_props`
   values match `mc`'s table on the A2 pair, with the ordinal rule checked under
   `CUDA_VISIBLE_DEVICES=1,0` and without it.
2. **Primary context and refcount.** Retain, release, reset, flags. Test: the
   `RM` trace of `mc` matches the 296 / 170 / 169 / 295 figures, or the difference is
   explained in the card's Differences.
3. **Explicit contexts and channel groups.** `cuCtxCreate` and `cuCtxDestroy` with
   the libcuda channel model and the compute state of `cuCtxCreate.md` section 3.
   Test: `init/ctx_create` against the `mc` twin; diff the channel classes and engine ids.
4. **Context properties, stack, limits, caches.** Pure host state first; the
   stack limit lazy (`cuCtxLimit.md`). Test: `init/ctx_create` and `init/ctx_misc`
   return values.
5. **SM resources and green contexts.** The split from the SM map, then the green
   context as an `mc_ctx_t`. Test: `init/green_ctx_cold` returns the same groups.
6. **Error strings, entry points, version.** Table-driven; small.
7. **Logs, profiler, coredump, checkpoint.** Last; they need producers that
   `mc` does not have.

## Where libmc can do better (not decided unless marked)

- **Lazy stack buffer** (`cuCtxLimit.md`): proposed.
- **Name and total memory cached** in the device table (`cuDeviceProperties.md`):
  libcuda re-queries the name on every call.
- **Lazy copy TSGs** (`cuCtxCreate.md`): untested; not in the decided model.
- **Usermode window and FERMI VA spaces at first context** rather than at
  `mc_driver_init`: open.
