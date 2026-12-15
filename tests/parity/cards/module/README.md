# Module family: modules, libraries, kernels, linking, launch, occupancy

libcuda's side of this family (what libcuda does, measured) is libcuda-research's `cards/module/README.md`.

## What libmc does now (the twins)

| Section | libcuda | libmc |
|---|---|---|
| `cuModuleLoadData` cubin, first and second | 0 ioctls | 10 each: 64 KiB device allocation, a host staging buffer, copy, free |
| `cuLaunchKernel` first launch | 0 | 0: the pool's graphics channels and their arenas are made with the context |
| `cuLaunchKernel` second launch | 0 | 0 |
| `cuLaunchKernel` spill (local memory) | 0 | `MC_EUNSUPPORTED` |
| module with a global | 2 MiB block | refused: `unsupported_section` (`module.c:309`) |
| occupancy, cluster queries, link, library | 0 calls | not implemented |

Design side: `mc_module_load_data` (`mc/module/module.c:477`) allocates one
device block and one staging block per module (`upload_code`, `module.c:440`);
`mc_launch_kernel` (`module.c:621`) builds the QMD in the channel arena and
publishes through `mc__channel_publish`. The first-launch cost is the lazy
channel setup on the stream (`mc__stream_compute`).

## Proposed libmc architecture

- **`mcl`** (bare driver calls, `mc/include/mc/mcl.h`): `mcl_rm_alloc`,
  `mcl_rm_control`, `mcl_uvm_map_external` already cover the allocations a
  module needs. Nothing new at this tier for modules.
- **`mc`** (libcuda-equivalent behaviour): a per-context code heap and a
  per-context local-memory region, both grown in 2 MiB HUGE blocks; a module
  record (`mc_module_t`) holding its sub-allocations; a library record
  (`mc_library_t`) wrapping a module with the lazy policy; `mc_function_t` with
  the attribute and parameter queries; an occupancy calculator over `mc_arch_sm`.
- **Feature flags.** `MC_FEAT_KERNEL_LAUNCH` and `MC_FEAT_COMPUTE_LAUNCH`
  exist. Proposed: `MC_FEAT_LOCAL_MEMORY` (after the local region lands),
  `MC_FEAT_MODULE_GLOBALS`, `MC_FEAT_CLUSTER_LAUNCH` (sm_90 and up),
  `MC_FEAT_MULTI_DEVICE`. Each is set from the architecture descriptor, not
  from the driver version.
- **Staging.** One reusable host staging block per context, not per load.

## Lazy-loading policy

Match libcuda as measured (`cuModuleLoad.md`, `cuLibraryLoadData.md`), not as documented:

1. `mc_init` reads `CUDA_MODULE_LOADING` (default LAZY) and records it.
2. Module load parses the image and allocates its globals block at load
   (libcuda does; a module with no globals allocates nothing).
3. Library load parses only. Its device allocation happens at the first kernel
   lookup under LAZY, and at load under EAGER.
4. Code placement uses the shared code heap proposed in `cuModuleLoad.md`; a load
   adds no allocation while the heap has room.

Reason: the measured libcuda behaviour is the reference; the difference between
modules and libraries is visible only in the trace.

## Ordered implementation plan

1. **Globals.** Accept `.nv.global` (`unsupported_section`), allocate one data
   block per module, apply relocations. Needed by `cuModuleGetGlobal`,
   `cuLibraryGetGlobal`, and any real kernel. Test: `glob_cubin` through `mc`.
2. **Code heap.** Replace the per-module 64 KiB block and staging buffer
   (`upload_code`) with a per-context heap and one reusable staging block.
   Target: 0 driver calls for a second cubin load, matching libcuda.
3. **Channel at `mc_init`.** Done: launches run on the pool's graphics
   channels, made with the context with their arenas; the first
   `cuLaunchKernel` makes 0 calls.
4. **Local memory.** A per-context region sized by the stack limit, grown and
   reallocated on `cuCtxSetLimit`-equivalent calls. Fill the QMD local-memory
   fields from Mesa NVK's `nak/qmd.rs`, pinned with golden bits in
   `tests/unit/mc_qmd_test.c`. Then remove the `describe_block` refusal.
5. **Occupancy and cooperative checks.** Pure computation over `mc_arch_sm`;
   `mc_launch_cooperative` refuses grids above the co-resident limit (60 blocks
   at 256 threads on the A2). Test values: 6, 5, 20/768, 24576 on the A2.
6. **Introspection and legacy shims.** `mc_function_get_name`, parameter info,
   attribute get and set; the legacy `cuParamSet*` / `cuLaunch*` as a
   per-function record over `mc_launch_kernel`.
7. **Libraries.** `mc_library_t` with the lazy policy, enumeration, globals,
   load from file (memfd or path).
8. **JIT link.** `mc_link_*` over `libnvidia-ptxjitcompiler`, with a cache
   keyed on the inputs; verify the disk cache behaviour first.
9. **Cluster launch and occupancy (Hopper gate).** `CU_LAUNCH_ATTRIBUTE_CLUSTER_DIMENSION`
   in the QMD for sm_90; `mc_occupancy_max_active_clusters` from the GPC
   topology. Verify on a Hopper: the A2 returns 912.
10. **Multi-device cooperative (multi-GPU gate).** Per-device launch with
    explicit ordering; not the deprecated multi-device call.
11. **Subgrids.** Blocked until signatures are known.
