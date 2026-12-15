# Graphs and user objects

libcuda's side of this family (what libcuda does, measured) is libcuda-research's `cards/graph/README.md`.

## Proposed libmc design

**Decision: a prebuilt pushbuffer per executable, not a host recording replayed
onto the stream at each launch.** The evidence:

1. Instantiate allocates ~90 KiB of vidmem per kernel node. Inferred: that is
   per-node launch state held on the device. A replay would not need it, so its
   presence points at a prebuilt form.
2. An update of changed parameters costs 0 calls and 0.31 to 0.37 ms at 1024 nodes; a
   re-instantiate costs 149 to 150 calls and 27 to 30 ms. That cheap update is what a
   prebuilt pushbuffer patched in place would give.
3. The launch cost grows with node count while making no driver call. Inferred:
   a replay repeats that host work on every launch, and a prebuilt pushbuffer
   does it once.

The replay is still the right model for a graph that is not yet instantiated and
for the stream's channel choice: libmc's `mc_stream_t` has a CE and a compute
channel (`mc/context/context.h`), so an executable keeps one prebuilt pushbuffer
per channel it uses, and a launch is one GPFIFO entry per channel in the order
`CLAUDE.md` gives (pushbuffer, GPFIFO entry, USERD GPPut, doorbell).

Tiers:

- **`mcl`** (`mc/include/mc/mcl.h`): only the driver calls. Needed: `mcl_rm_alloc`
  for the `NV01_MEMORY_SYSTEM` launch object and the vidmem blocks; `mcl_rm_map_memory`
  for the CPU mapping; `mcl_uvm_map_external` and `mcl_uvm_unmap_external` for
  ranges; `mcl_rm_free` for the release. All exist.
- **`mc`**: the graph object model, node records, the executable pool, the
  prebuilt pushbuffer and its update path, enables, conditional and external
  semaphore nodes, user objects, and the graph-memory counters. Nothing here
  needs a new `mcl` call.

Files to build on: `mc/channel/channel.c` (pushbuffer and GPFIFO buffers),
`mc/module/module.c` (`mc_launch_kernel`), `mc/stream/stream.c` and `mc/stream/memcpy.c`
(stream and copy paths), `mc/memory/alloc.c` (device buffers).

## Feature gates

Measured on the A2 (driver 615.71.09), by the probes behind the research cards.

- `MC_FEAT_STREAM_MEM_OPS`: batch memory-op nodes, set from
  `CU_DEVICE_ATTRIBUTE_CAN_USE_STREAM_MEM_OPS`. The attribute reads 0 on the A2,
  though the node adds and instantiates; libmc refuses the node there and names
  the gate. Verify on a board that reads 1.
- `MC_FEAT_GRAPH_DEVICE_LAUNCH`: device-side launch. The instantiate flag is
  accepted on the A2; a device launch call has not been run. Verify on hardware
  that runs the probe.
- `MC_FEAT_GRAPH_CONDITIONAL`: conditional nodes. Creation, instantiate and launch
  run on the A2; the device-side condition set does not yet. Gate until a kernel
  that calls the device set runs on the A2 and on a Hopper board.
- `MC_FEAT_EXT_SEMAPHORE`: external semaphore nodes. Only zero-semaphore nodes
  were measured, because an import needs an exportable object the harness lacks.

## Ordered implementation plan

1. Graph object, nodes, edges, queries, clone, user objects. Host only; unit
   tests in `tests/unit`. Zero calls, which is the point.
2. Kernel, memset, memcpy, event and host nodes with `Get`/`Set`. Reuse
   `mc_launch_kernel`, `mc_memcpy_async`, `mc_event_record`, `mc_stream_wait_event`.
3. Instantiate with a prebuilt pushbuffer per channel, and a launch of one GPFIFO
   entry per channel. Upload is a stream wait, not a copy, until a measurement
   shows it must copy.
4. Update: parameter-only changes rewrite the pushbuffer slots; a topology change
   returns the same `CUgraphExecUpdateResult`. Check against `graph/scale`.
5. Executable pool: 2 MiB blocks, free list, release at context teardown. Then
   the beyond-libcuda release policy (see `graph_instantiate.md`).
6. Graph memory: alloc and free nodes, counters, trim, with backing sized to the
   request (see `graph_mem_cond.md`).
7. Conditional nodes, after the device-side condition set is measured.
8. External semaphore nodes, after an import path exists.
9. Batch memory-op nodes, behind the stream-memory-ops gate.
