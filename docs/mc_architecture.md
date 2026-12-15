# libmc architecture

This page maps the library's internals. The public contract is `mc/include/mc/mc.h`.
The exact ioctl fields, class IDs and method words live beside the code that
depends on them; each section below names the file to read.

`libmc` talks directly to NVIDIA's private RM and UVM interfaces. Each build
targets one verified driver release, listed in `compat/nvidia.cmake`
and ships architecture backends for Hopper
(`mc/arch/hopper`), Ampere GA100 (`mc/arch/ampere`), Ampere GA10x
(`mc/arch/ampere_ga10x`) and Ada (`mc/arch/ada`). Features are not uniform across
them: query `mc_feature_supported()` rather than assuming from the driver version.

## The big picture

Four layers, each built on the one before it, from `mc/gpu/init.c` to `mc/channel/submit.c`.

**Process.** `mc_driver_init()` (`mc/gpu/init.c`) first checks that the loaded
RM matches the pinned source (`check_driver_version`). It then opens one RM
client on `/dev/nvidiactl` and one UVM file descriptor, and builds per-GPU
state in the order libcuda's `cuInit` does. The device table
(`mc/gpu/device_table.c`, `mc__device_ordinals`) orders GPUs by CUDA ordinal and
honours `CUDA_VISIBLE_DEVICES`. Per-GPU objects are handed out by
`mc__gpu_acquire` (`mc/gpu/acquire.c`), which runs `mc_driver_init` if it has not
run yet.

**Context.** A context is either a device's primary context
(`mc_device_primary_ctx_retain` in `mc/context/primary.c`; `mc_init()` retains
device 0's) or one the caller builds with `mc_init_ex` (`mc/context/context.c`).
Both go through `mc__ctx_build` (`mc/context/context.c`), which borrows one GPU's
objects through `mc__gpu_acquire`, opens that GPU's own `/dev/nvidia<minor>`,
and builds its own VA spaces and channels. A process may hold several contexts,
and a GPU may back several of them. The Paper-F1 VA pool is process-global and
reference-counted (`mc__va_pool_init` and `mc__va_pool_fini` in
`mc/gpu/vaspace.c`), so each context holds a reference until `mc_fini` drops it.

**Channels.** The context's channel pool (`mc/channel/pool.c`) holds
`MC_POOL_GR_CHANNELS` (8) graphics channels in one TSG share, and one TSG of
`MC_POOL_COPY_CHANNELS` (4) copy channels per copy engine, in the UVM VA space
(`mc/channel/pool.h`). A channel is held by its owner: the pool, a stream
(`mc/channel/channel.c` brings up the UVM shape of a stream's channels), or a
research path (`mc/experimental/ext.h`, with the carrier shape in
`mc/experimental/carrier_channel.c`).

**Submission.** A copy or launch is written into the channel's pushbuffer, its
GPFIFO entry is published, USERD `GP_PUT` is advanced, and the doorbell is rung
(`mc__ring_doorbell` in `mc/channel/submit.c`). The method words come from
`mc/hal/methods.c`, and the host's waits live in `mc/channel/sync.c`.

Beside these, the memory side is the allocation table (`mc/memory/alloc.c`), the
blocks and windows that back device and host allocations (`mc/memory/block.c`),
the stream-ordered pools (`mc/memory/pool/mempool.c`), and the Paper-F1 VA pool
(`mc/gpu/vaspace.c`), in which UVM host allocations are placed.

## Layer boundaries

| Layer | Owner | libmc interaction |
|---|---|---|
| Public API | `mc/include/mc/mc.h` and its topic headers | `mc.h` includes `mc_device.h`, `mc_mem.h`, `mc_mempool.h`, `mc_pointer.h`, `mc_stream.h`, `mc_uvm.h`, `mc_kernel.h`, `mc_types.h` |
| Interop | `mc/include/mc/mc_interop.h`, `mc/context/interop.c` | Views of a context's driver objects |
| Raw tier | `mc/include/mc/mcl.h`, `mc/driver/mcl.c` | The `mcl_ioctl` choke point, its hook, and raw RM and UVM calls |
| Process | `mc/gpu/init.c`, `mc/gpu/device_table.c`, `mc/gpu/device.c` | `mc_driver_init`, the GPU table, and the `mc_device_get_*` queries |
| Context | `mc/context/context.c`, `mc/context/primary.c` | `mc_init`, `mc_init_ex`, `mc_fini`, and primary-context retain and release |
| RM client | `mc/driver/rm.c`, `rm_memory.c`, `rm_channel.c`, `rm_info.c` | Device, subdevice, VA-space, TSG, channel, engine, memory and control objects |
| UVM client | `mc/driver/uvm.c` | GPU and VA-space registration, external ranges, and channel registration |
| Channels | `mc/channel/channel.c`, `mc/channel/pool.c`, `mc/stream/stream.c`, `mc/channel/sync.c` | Channel bring-up per role, the pool, streams, and the host's wait policy |
| Submission | `mc/channel/submit.c`, `mc/hal/methods.c` | Copy and compute methods, GPFIFO entries, USERD updates, and doorbells |
| VA-space policy | `mc/gpu/vaspace.c`, `mc/experimental/carrier_vas.c` | The Paper-F1 identity pool; the research paths' carrier VA spaces |
| Allocation | `mc/memory/alloc.c`, `mc/memory/block.c`, `mc/memory/pool/mempool.c`, `mc/stream/prefetch.c`, `mc/memory/advise.c`, `mc/memory/pointer.c`, `mc/memory/meminfo.c` | Allocation table, blocks and windows, stream-ordered pools, managed-memory advice and prefetch, and queries |
| Copy | `mc/stream/memcpy.c` | Copy dispatch by VA space and agent |
| Modules | `mc/module/cubin.c`, `mc/module/module.c`, `mc/hal/launch.c` | Cubin parsing, module loading, and launch |
| Architecture | `mc/hal/arch.h`, `mc/hal/detect.c`, `mc/hal/registry.c`, `mc/arch/<name>/` | Chip detection, the per-architecture descriptor, and the backend hooks |
| Features | `mc/gpu/feature.c`, `mc/experimental/features.c` | What this GPU and build provide, derived from the descriptor |
| Compute | `mc/arch/hopper/qmd_v04.c`, `mc/arch/ampere/qmd_v03.c`, `mc/experimental/cbuf.c`, `mc/experimental/compute.c` | QMD construction per version, constant-buffer filling, and compute-channel submission |
| SM-authored copy | `mc/experimental/sm_owner.c`, `mc/experimental/kernels/` | An SM thread authors work for a copy-engine channel |

RM owns object creation and engine scheduling (`mc/driver/rm.c`). UVM owns the
external-range and channel registration path (`mc/driver/uvm.c`). The PBDMA
fetches GPFIFO entries and method streams, and a copy engine executes transfers.
Completion is observed through a semaphore that the host polls
(`mc/channel/sync.c`).

## Context initialization

`mc__ctx_build` (`mc/context/context.c`) performs these steps, in this order:

1. Acquire the GPU of the requested CUDA ordinal from the process state
   (`mc__gpu_acquire`, `mc/gpu/acquire.c`). The first context on a GPU requests
   the boost clock and registers the GPU's VA space with UVM; later contexts share
   that registration. Open the GPU's `/dev/nvidia<minor>` and register it with the
   RM client. Reserve the Paper-F1 VA pool.
2. Identify the chip and select its backend (`mc__detect_arch`,
   `mc/hal/detect.c`). An unsupported chip fails with `MC_EARCH` before any
   architecture-specific object is allocated. The features this GPU and build can
   provide are derived from the descriptor (`mc/gpu/feature.c`).
3. Select a copy engine. `mc__list_copy_engines` (`mc/channel/engine.c`) keeps
   the sysmem-capable LCEs that are not GRCEs, and the first one drives the pool's
   TSGs and channels.
4. Intersect the features the caller asked for with those available. A primary
   context asks for `MC_FEATURES_BASIC` and kernel launch
   (`PRIMARY_FEATURES` in `mc/context/primary.c`). `mc_init_ex` takes an explicit
   mask, and `MC_FEATURES_ALL` when the mask is zero (`mc/context/context.c`).
   Requesting an unavailable feature is not an error; the result is queried with
   `mc_feature_supported()`.
5. Bring up the research paths' VA spaces, doorbell PTEs and channels, if the
   build includes them and the features asked for are available
   (`mc/experimental/ext.c`). The sysmem carrier and the FB carrier are separate
   features. The FB carrier, and the BAR1 doorbell PTE it relies on, exist only
   where the backend has a BAR1 usermode aperture: `usermode_bar1_capable` is true
   on Hopper and false on the Ampere and Ada descriptors
   (`mc/arch/hopper/backend.c`, `mc/arch/ampere/backend.c`,
   `mc/arch/ampere_ga10x/backend.c`, `mc/arch/ada/backend.c`).
6. Create the channel pool (`mc__pool_init`, `mc/channel/pool.c`), the default
   stream and its state (`mc__streams_init`), and the block state (`mc__block_init`).
   Create the prefetch semaphore pool (`mc__prefetch_init`, `mc/stream/prefetch.c`).
7. Bring up the research paths' carrier channels, if any (`mc/experimental/ext.c`).

Failure at any step unwinds through `mc__ctx_teardown` and returns an error;
`mc_init` never terminates the caller. `mc_fini` (`mc/context/context.c`) drains
channels before it releases the mappings, memory, engine objects, VA spaces,
device objects and file descriptors that they use. Cleanup is best-effort, so one
failed release does not strand the rest of the object tree.

## VA spaces and channel roles

| VA space | Addressing | Intended use |
|---|---|---|
| `MC_VAS_UVM` | CPU VA equals GPU VA for host allocations | Ordinary host-authored H2D and D2H copies (`mc/memory/block.c`) |
| `MC_VAS_SYSMEM_CARRIER` | CPU and GPU VAs may differ | Host- or SM-authored copies, with the submission state in host memory (`mc/experimental/sm_owner.c`) |
| `MC_VAS_FB_CARRIER` | CPU and GPU VAs may differ | Submission state in device memory, so the SM's setup writes stay on the GPU; only the doorbell crosses PCIe (`mc/experimental/sm_owner.c`) |

The UVM identity mapping is deliberate. libcuda reserves a 4 GiB `PROT_NONE`
window at `0x200000000`, maps RM memory into it with `MAP_FIXED`, and registers
the same addresses as UVM external ranges. libmc mirrors that shape
(`mc/gpu/vaspace.c`, `MC_VA_POOL_BASE` in `mc/base/limits.h`). The evidence is in
the [research log][paper-f1].

Carrier memory is RM memory mapped into a carrier VA space. It is allocated only
by `mc_carrier_malloc_device`, `mc_carrier_malloc_host` and
`mc_carrier_malloc_host_wc`, and it is copied with `mc_carrier_memcpy`
(`mc/experimental/carrier.c`). `mc_carrier_gpu_va` returns the GPU VA for a
carrier CPU pointer (`mc/experimental/carrier.c`).

## Submission path

A host-authored synchronous copy follows this chain:

1. Validate both pointers, sizes, VA-space membership and direction
   (`mc/stream/memcpy.c`).
2. Write the copy-engine method stream into the channel pushbuffer
   (`mc__write_transfer_methods`, `mc/hal/methods.c`).
3. Publish a GPFIFO entry that points at that stream (`mc__write_gp_entry`,
   `mc/hal/methods.c`).
4. Update USERD `GP_PUT`, order the writes, and ring the doorbell
   (`mc__ring_doorbell`, `mc/channel/submit.c`). The doorbell is at offset `+0x90`
   of the mapped USERMODE window, which each backend records as
   `lay.vf_doorbell_offset`; `tests/unit/mc_arch_desc_test.c` checks that they
   agree.
5. Wait for the copy engine's release semaphore (`mc__channel_wait`,
   `mc/channel/sync.c`), or return a fault status once the channel's error
   notifier reports that RM tore it down (`mc__channel_fault_status`,
   `mc/channel/submit.c`).

The bit-exact GPFIFO, method-header, USERD and doorbell formats are documented in
the [GPFIFO reference][gpfifo]. The SDK `DRF_*` macros in `mc/hal/methods.c` and
`mc/channel/submit.c` implement them.

Submission choices that the formats leave open:

- The host-authored copy issues two `LAUNCH_DMA` methods: the transfer, then a
  semaphore-only release (`mc__write_transfer_methods`, `mc/hal/methods.c`). The
  stream shape libcuda emits for a D2H copy on H100 is described in the
  [GPFIFO reference][gpfifo] (section 6).
- Every transfer's method stream starts with `SET_OBJECT` on subchannel 4
  (`NVA06F_SUBCHANNEL_COPY_ENGINE`, `mc/hal/methods.c`), because the channel may
  have been bound before and not torn down.
- Copies use the pitch layout (`_SRC_MEMORY_LAYOUT` and `_DST_MEMORY_LAYOUT`
  set to `_PITCH`, `mc/hal/methods.c`).
- Each pool slot (`MC_POOL_SLOT_BYTES`, `mc/channel/pool.h`) holds the channel's
  GPFIFO ring at offset 0 and its USERD at `MC_POOL_USERD_OFFSET` (`0x2000`),
  both set up in `mc/channel/pool.c`.

## Failure boundaries

- A driver/source mismatch fails before RM objects are allocated
  (`check_driver_version`, `mc/gpu/init.c`).
- An unsupported GPU, or one whose device does not expose the backend's classes,
  fails with `MC_EARCH` before any architecture-specific object is allocated
  (`mc/context/context.c`, `mc/hal/detect.c`).
- A GPU with no usable copy engine fails `mc__ctx_build` with an error
  (`mc/context/context.c`).
- An operation whose feature this GPU or build does not provide returns
  `MC_EUNSUPPORTED` at the call; the test for `mc_memcpy_sm` checks this
  (`tests/unit/mc_memcpy_sm_test.c`).
- Carrier copy pointers outside the carrier, or in two different carrier VA
  spaces, are rejected (`mc_carrier_memcpy`, `mc/experimental/carrier.c`).
- Ordinary copy and stream waits have no timeout: `mc__channel_wait` calls
  `mc__channel_wait_for` with a timeout of 0 (`mc/channel/sync.c`). They return a
  fault status (`MC_EILLEGAL_ADDRESS` or `MC_ELAUNCH_FAILED`) when the channel
  faults (`mc__channel_fault_status`, `mc/channel/submit.c`).
- The waits on a GPU-rung channel in the experimental doorbell and SM-owner paths
  give up with `MC_ETIMEOUT` after `MC_TIMEOUT_MS` (2000 ms, `mc/base/limits.h`).
  The clock restarts whenever the semaphore moves (`mc__channel_wait_for`,
  `mc/channel/sync.c`). `mc__drain_channel` gives up after the same interval at
  teardown and logs a warning.
- libmc does not service or replay GPU faults; it reports them as channel
  failures (`mc/channel/submit.c`).

## Threading

`mc/include/mc/mc.h` states the contract: a context takes one call at a time, and
different contexts may be driven from different threads. `mc_driver_init` and the
device queries hold a process-wide mutex (`mc/gpu/init.c`) and may be called from
any thread. A context starts one prefetch worker thread the first time a prefetch
has to queue (`mc/stream/prefetch.c`).

## Measurements

These are the library's own records. The libcuda-side observations are in the [research log][paper-f1] and [boost][boost] links below.

### Paper-F1 VA identity

The original path gave each CPU-visible RM allocation a CPU VA and a different
UVM GPU VA. libcuda reserves a 4 GiB window at `0x200000000` and maps each
host allocation at the same address as its UVM external range
([research log][paper-f1]); `mc/gpu/vaspace.c` follows that shape: one anchored
pool at `0x200000000`, with CPU VA equal to GPU VA for every UVM host mapping.

### Performance boost

libcuda's capture contains one `NV2080_CTRL_CMD_PERF_BOOST` on the subdevice,
with flags `CMD_BOOST_TO_MAX | CUDA_YES` and infinite duration
([research log][boost]). libmc makes the same request in `mc__gpu_acquire` when
the GPU's first context is built, and clears it in `mc__gpu_release` when the
GPU's last context is released (`perf_boost` in `mc/gpu/acquire.c`).

## Reproducing the supported path

```sh
git submodule update --init --depth 1
cmake --preset default && cmake --build build && ctest --preset default
sudo python3 tools/run_mc_tests.py --quick
```

`tools/run_mc_tests.py` needs a supported GPU, root access to the NVIDIA device
nodes, and the `nvidia` and `nvidia-uvm` modules of the release libmc was built
for. It asks `mc_features_demo --porcelain` what the GPU provides, and reports a
cell whose feature is absent as `SKIP` rather than running it. Fewer executed
cells on Ampere or Ada is therefore expected; the failure count should be zero.

[paper-f1]: https://github.com/maxime-peim/libcuda-research/blob/dd52b461cfc80f8c5efe6339a4e3516f54ecdadc/docs/findings.md#paper-f1-va-identity
[boost]: https://github.com/maxime-peim/libcuda-research/blob/dd52b461cfc80f8c5efe6339a4e3516f54ecdadc/docs/findings.md#performance-boost
[gpfifo]: https://github.com/maxime-peim/libcuda-research/blob/dd52b461cfc80f8c5efe6339a4e3516f54ecdadc/docs/gpfifo_pushbuffer_reference.md
