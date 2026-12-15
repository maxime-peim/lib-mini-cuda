# libmc

A small CUDA-runtime-like library over the raw NVIDIA driver ioctl
surface — no `libcuda` or `cudart`. Normal builds use the committed
per-architecture kernel bytes and do not require `nvcc`; `nvcc` is needed only
to regenerate them.

The library wraps the raw ioctl-and-submit machinery behind a small
public API.  It supports:

- Synchronous **Host ⇄ Device byte copies** through a CE engine, using
  either a host-authored or SM-authored submission strategy.
- Allocation in either the **UVM-managed VA space** (Paper-F1
  anchored, single-pool ergonomics) or the **carrier VA space** (the
  non-UVM FERMI_VASPACE_A shared by the DMA + compute channels).
- A **GPU-resident submission** path: an SM thread authors the entire
  CE-channel submission (pushbuffer, GPFIFO entry, USERD GP_PUT, BAR1
  doorbell) from device code.  Needs a BAR1 usermode aperture, so it is
  Hopper-only today — see *Optional features* below.

For the process, context and channel picture, read
[`../docs/mc_architecture.md`](../docs/mc_architecture.md) first.

## API

The public headers are in `include/mc/`.  `mc.h` includes the stable topic
headers (`mc_types.h`, `mc_device.h`, `mc_mem.h`, `mc_mempool.h`,
`mc_pointer.h`, `mc_stream.h`, `mc_uvm.h`, `mc_kernel.h`); `mc_interop.h`,
`mcl.h` and `mc_experimental.h` are separate, see *Public tiers* below.  The
signatures that most programs need:

```c
/* Process and context.  mc_init retains ordinal 0's primary context;
 * mc_init_ex makes a context of the caller's own, with the features asked for. */
mc_status_t  mc_driver_init(unsigned flags);      /* optional: mc_init runs it */
mc_status_t  mc_device_get_count(int *count);     /* CUDA ordinals */
mc_status_t  mc_init(mc_ctx_t **out_ctx);
mc_status_t  mc_init_ex(mc_ctx_t **out_ctx, const mc_init_params_t *params);
mc_status_t  mc_fini(mc_ctx_t *ctx);             /* releases a primary context */
mc_status_t  mc_device_primary_ctx_retain(mc_ctx_t **out_ctx, int dev);
mc_status_t  mc_device_primary_ctx_release(int dev);
mc_status_t  mc_device_primary_ctx_reset(int dev);
bool         mc_feature_supported(const mc_ctx_t *ctx, mc_feature_t feature);

/* Allocation, in the UVM VA space (Paper-F1 anchored for host allocs).  The
 * carrier VA spaces have their own allocators, mc_carrier_malloc_*, in
 * mc_experimental.h. */
mc_status_t  mc_malloc_device (mc_ctx_t *ctx, size_t n, void **out_ptr);
mc_status_t  mc_malloc_host   (mc_ctx_t *ctx, size_t n, void **out_ptr);
mc_status_t  mc_malloc_host_wc(mc_ctx_t *ctx, size_t n, void **out_ptr);
mc_status_t  mc_malloc_managed(mc_ctx_t *ctx, size_t n, void **out_ptr);
mc_status_t  mc_host_register  (mc_ctx_t *ctx, void *ptr, size_t n, unsigned flags);
mc_status_t  mc_host_unregister(mc_ctx_t *ctx, void *ptr);
mc_status_t  mc_free           (mc_ctx_t *ctx, void *p);
mc_status_t  mc_gpu_va         (mc_ctx_t *ctx, const void *user_ptr, unsigned flags, uint64_t *out_gpu_va);

/* Copy, as cuMemcpy: the host writes the channel's pushbuffer and rings the
 * doorbell; the copy engine performs the copy.  The GPU-authored variant,
 * mc_memcpy_sm, is in mc_experimental.h. */
mc_status_t  mc_memcpy(mc_ctx_t *ctx, const void *dst, const void *src, size_t n);

/* Streams and events.  Every call takes the context first; a stream or event
 * made on another context is refused with MC_EINVAL. */
mc_status_t  mc_stream_create      (mc_ctx_t *ctx, mc_stream_t **out_stream);
mc_status_t  mc_stream_synchronize (mc_ctx_t *ctx, mc_stream_t *stream);
mc_status_t  mc_memcpy_async       (mc_ctx_t *ctx, const void *dst, const void *src, size_t n,
                                    mc_stream_t *stream);
mc_status_t  mc_event_create       (mc_ctx_t *ctx, mc_event_t **out_event);
mc_status_t  mc_event_record       (mc_ctx_t *ctx, mc_event_t *event, mc_stream_t *stream);
mc_status_t  mc_stream_wait_event  (mc_ctx_t *ctx, mc_stream_t *stream, mc_event_t *event);

/* Kernels: load a cubin built for this GPU, then launch on a stream. */
mc_status_t  mc_module_load_data  (mc_ctx_t *ctx, const void *image, size_t len,
                                   mc_module_t **out_module);
mc_status_t  mc_module_get_function(mc_module_t *module, const char *name,
                                    mc_function_t **out_function);
mc_status_t  mc_launch_kernel     (mc_function_t *f, uint32_t grid_x, uint32_t grid_y,
                                   uint32_t grid_z, uint32_t block_x, uint32_t block_y,
                                   uint32_t block_z, uint32_t shared_bytes,
                                   mc_stream_t *stream, void **params);
```

The rest of the allocator, pool, pointer, managed-memory and device-query
surface is in the topic headers: pools and their sharing in `mc_mempool.h`,
`cuMemAllocAsync`-style calls and attributes, managed advice, prefetch and
range queries in `mc_uvm.h`, pointer attributes in `mc_pointer.h`, device
queries in `mc_device.h`.

One entry point covers both directions.  `mc_memcpy` looks each pointer up
in the allocation table, so it already knows which side is device and which
is host, and builds the method stream accordingly.  The parameter names
predate that unification and read more narrowly than the function behaves.

Research entrypoints (`mc_dbell_demo_ring`, `mc_memcpy_gpu_doorbell_ce`,
`mc_memcpy_gpu_doorbell_sm`, `mc_compute_doorbell_kernel`,
`mc_compute_get_scratch`) are declared in `mc_experimental.h`.  Each is a
chain-of-evidence demo for one path the library can drive (host-doorbell,
CE-doorbell, SM-doorbell, etc.); see that header for their contracts.

### Threading

A context takes one call at a time: callers must not call into one context
from two threads at once.  `mc_driver_init` and the device queries
(`mc_device_get_*`) hold a process-wide lock and may be called from any
thread.  Each context runs one internal worker thread for `mc_mem_prefetch`,
started by the first prefetch that has to queue.

## Devices and contexts

`mc_driver_init` is libcuda's `cuInit`: it builds the process-wide state
once, for every GPU in the machine.  Its GPUs are numbered by CUDA ordinal,
in PCI order, and `CUDA_VISIBLE_DEVICES` filters and reorders that list the
way libcuda's does; `mc_device_get_count` and the other `mc_device_get_*`
queries answer for that numbering.

`mc_init()` retains ordinal 0's primary context, shared by every caller and
brought up with what a libcuda program has (`mc/context/primary.c`).
`mc_init_ex()` makes a context of the caller's own, on the ordinal and with the
feature mask in `mc_init_params_t`.  Several contexts may be open at once, on one GPU
or on several: each borrows the GPU's objects and opens its own device node,
and the VA pool is shared by reference count.

## VA spaces

Three VA spaces: the UVM one behind the stable allocators, and two carriers
behind the experimental `mc_carrier_malloc_*`:

- **`MC_VAS_UVM`** — UVM-managed `FERMI_VASPACE_A` allocated with
  `IS_EXTERNALLY_OWNED`.  For host allocs, the returned CPU pointer
  is **also the GPU VA** (Paper Finding 1: anchored in reserved address
  space, the window slot of a host block).  Used by `mc_memcpy`
  through the *primary UVM channel* — same as today's vanilla CUDA
  H2D/D2H path.

- **`MC_VAS_SYSMEM_CARRIER`** — non-UVM `FERMI_VASPACE_A` whose channel
  resources (PB / GPFIFO / USERD / sema) live in sysmem.  Each
  NVOS46 mapping into the VAS allocates its own
  `NV50_MEMORY_VIRTUAL` carrier sized to the source `hMemory`, with
  `dmaOffset = 0` (RM picks the GPU VA).  This mirrors libcuda's
  per-resource shape.  On Hopper, in a build with the research paths, it also holds
  the BAR1 doorbell PTE (`experimental/ext.c`).  It is shared by the **DMA
  channel** (a second carrier-bound CE) and, with the research paths, the
  **compute channel**.  For host allocs, CPU and GPU VAs are **distinct**
  (kernel-chosen CPU mapping; RM-chosen GPU VA); recover the GPU VA
  via `mc_carrier_gpu_va(ctx, ptr, &gpu_va)`.  `mc_carrier_memcpy` routes
  through the DMA channel; with `mc_memcpy_sm`, the sm_owner kernel
  runs on the compute channel and authors the DMA channel's
  submission from device code.

- **`MC_VAS_FB_CARRIER`** — sibling carrier whose channel resources
  (PB / GPFIFO / USERD) live in **FB (HBM)**, not sysmem.  It serves the research
  paths only: they bring it up (`experimental/ext.c`), and a build without them
  (`MC_ENABLE_EXPERIMENTAL=OFF`) offers neither it nor `MC_FEAT_CARRIER_FB`.  Same
  per-resource carrier shape as `MC_VAS_SYSMEM_CARRIER`, but three
  channels (HOST_DMA + SM_VICTIM_DMA + COMPUTE), where the SM-authored
  path on the sysmem carrier reuses its HOST_DMA channel as the victim.  The
  point is the SM-authored hot path: with everything in FB, an SM
  thread's pushbuffer / GPFIFO entry / USERD GPPut writes never
  cross PCIe — only the BAR1 doorbell ring at the end is an MMIO
  write.  The release semaphore for the SM-authored copy is
  sysmem-resident (allocated alongside the FB victim DMA channel)
  and the host polls it after the compute kernel returns:  PCIe
  producer-side ordering of MWrs from one Requester ID into
  sysmem (D2H) and `FLUSH_ENABLE` on the LAUNCH_DMA (H2D) make
  the sema observation a valid completion gate without an
  on-GPU spin-wait.

`mc_init` brings up the channels the requested features need: at most six
(UVM, sysmem-DMA, sysmem-compute, FB-HOST_DMA, FB-SM_VICTIM_DMA, FB-compute),
but fewer where a feature is unavailable or unrequested.  On Ampere, Ada and
GA10x the three FB-carrier channels are never created at all, and
`mc_init_ex(MC_FEATURES_BASIC)` creates neither carrier.  Memory in a
carrier comes from the experimental `mc_carrier_malloc_*` and moves with
`mc_carrier_memcpy`; `mc_malloc_*` memory lives in the UVM VA space.  Neither
is addressable from the other's channels, so `mc_memcpy` and
`mc_carrier_memcpy` each return `MC_EINVAL` for the other's pointers.

### Paper-F1 invariant

`mc_malloc_host(ctx, n, &p)` stores a pointer that is **both
the CPU VA and the GPU VA**.  This is a hard invariant baked into UVM's
external-range registration — violating it produces intermittent
GPU-MMU corruptions on H100 PCIe (25–34 % failure rate before this was
understood; see [the Paper-F1 evidence][paper-f1]).  The library anchors every
UVM-host allocation in address space it reserved, so users don't think about
it: every allocation is a piece of a host block mapped over its window slot,
the slot's own pinned pages for cached memory, RM's write-combined sysmem
mapped through nvidiactl for `mc_malloc_host_wc`.

`mc_carrier_malloc_host(ctx, MC_VAS_SYSMEM_CARRIER, n, &p)` and the
`MC_VAS_FB_CARRIER` variant are **not** F1-anchored: the returned
pointer is the CPU VA only.  The GPU VA is RM-chosen inside the
carrier and recoverable via `mc_carrier_gpu_va(ctx, ptr, &gpu_va)`.

`mc_malloc_device` and `mc_carrier_malloc_device` return a GPU-only VA cast
to `void *`, not CPU-dereferenceable.

A request of up to 2 MiB shares a 2 MiB RM block with other
small requests, as libcuda's `cuMemAlloc` does; `mc_free` returns the block to
RM with its last piece.

### Coherency note

Host allocs are cacheable (write-back) on the CPU side; the library
handles ordering in both transfer arms.  Under `mc_memcpy_sm` the
caller's buffer is only ever read by the Copy Engine, and CE reads of
sysmem are cache-coherent DMA on x86 — dirty CPU cache lines are
snooped, so no caller-side flushing is needed.  The channel state the
SM kernel itself reads (pushbuffer, GPFIFO, USERD, semaphores, CB0) is
library-owned write-combined memory made visible by the library's own
SFENCE discipline; callers never touch it.  See the `mc_malloc_host`
doc-comment in `mc_mem.h`.

## Minimal user program

```c
#include <mc/mc.h>
#include <string.h>

int main(void) {
    mc_ctx_t *ctx;
    if (mc_init(&ctx) != MC_OK) {
        return 1;
    }

    size_t    n = 64 * 1024 * 1024;
    uint32_t *h = nullptr;
    uint32_t *d = nullptr;
    if (mc_malloc_host(ctx, n, (void **)&h) != MC_OK ||
        mc_malloc_device(ctx, n, (void **)&d) != MC_OK) {
        return 1;
    }

    memset(h, 0xAB, n);
    mc_memcpy(ctx, d, h, n);
    memset(h, 0, n);
    mc_memcpy(ctx, h, d, n);
    /* h now holds 0xAB bytes again. */

    mc_free(ctx, d);
    mc_free(ctx, h);
    mc_fini(ctx);
}
```

Build into `bin/` so the same relative runtime path as the repository's test
binaries applies:

```sh
cc -Imc/include myapp.c -Lbuild/lib -lmc -Wl,-rpath,'$ORIGIN/../lib' -o build/bin/myapp
```
Initialize the pinned official driver-source submodule, then from the repository
root run `cmake --preset default` and `cmake --build build --target mc` (or
`--target mc_demo`; see `tests/mc/mc_demo.c` for the full-featured demo).
`NVIDIA_SRC` may point at a checkout of any verified driver release
(`cmake -DVER=<release> -P cmake/fetch_driver.cmake`), or of another release
with `-DMC_ALLOW_UNTESTED_DRIVER=ON` (see the top-level README).

For the SM-authored path, allocate carrier buffers (sysmem or FB) with
`mc_carrier_malloc_*` and call `mc_memcpy_sm` (all in `mc_experimental.h`):

```c
mc_vas_t carrier = MC_VAS_SYSMEM_CARRIER;   /* or MC_VAS_FB_CARRIER */
void *d = nullptr;
void *h = nullptr;
mc_carrier_malloc_device(ctx, carrier, n, &d);   /* check the status in real code */
mc_carrier_malloc_host  (ctx, carrier, n, &h);
mc_carrier_memcpy(ctx, d, h, n);   /* seed HBM */
mc_memcpy_sm(ctx, h, d, n);        /* SM authors the D2H */
```

See `tests/mc/mc_carrier_demo.c` (use `--fb` to exercise the
FB-carrier path) and `tests/mc/mc_sm_owner_demo.c`.

## Scope / restrictions

- **Exact driver ABI.**  Each build is verified against every NVIDIA
  release from 595.44.02 through 620.85.02 (`MC_NVIDIA_VERIFIED` in
  `compat/nvidia.cmake`), and targets exactly one release: the one in `NVIDIA_SRC`.
  `mc_init` returns `MC_EVERSION` before allocating RM objects when the loaded driver
  differs; private RM/UVM interfaces are not assumed compatible across
  releases.
- **Several contexts.**  A process may open several contexts, on one GPU or on
  several.  The process-wide state (`mc_driver_init`, the GPU objects and the
  Paper-F1 VA pool) is shared and reference-counted; each context owns its own
  device node, VA spaces, channels and allocations.
- **Synchronous by default.**  `mc_memcpy` returns only after the relevant
  semaphore fires, however long that takes, or with `MC_EILLEGAL_ADDRESS` or
  `MC_ELAUNCH_FAILED` once RM has torn the channel down after a GPU error:
  every channel carries an error notifier RM fills, as UVM's do.
- **A fault poisons the context**, as libcuda's does (libcuda-research
  `module/fault`): streams share the pool's channels, so after a GPU fault
  every call on the context returns it, and `mc_fini` releases it.
- **Queued work.**  `mc_memcpy_async` and `mc_launch_kernel`
  queue on a stream instead.  The waits of the experimental doorbell and
  SM-owner paths, which wait on channels the GPU rings, give up after
  `MC_TIMEOUT_MS` (2 s) with `MC_ETIMEOUT` (`mc_experimental.h`); the drain at
  teardown gives up after as long, with a warning.
- **Size bounds.** Per allocation and per transfer: 1 ≤ n ≤ 4 GiB − 1.
  CE's `LINE_LENGTH_IN` is a 32-bit method. Internal mappings round and align
  ranges as required. The demonstration CLI uses dword-aligned sizes because
  its pattern generator operates on `uint32_t`; that is not a library limit.
- **Environment.**  Set `MC_VERBOSE=1` for debug-level stderr output.
  Requires `sudo` for `/dev/nvidia0`, `/dev/nvidiactl`,
  `/dev/nvidia-uvm`.
- **`mc_memcpy_sm` and research instrumentation.** Matching official kernel
  modules need no doorbell setting. If the instrumented modules from
  `libcuda-research` are loaded, set `nv_dbell_disable_intercept=1`; otherwise
  their doorbell-watchpoint shadow page absorbs the SM-issued write.

### Optional features

Not every GPU can do everything libmc implements.  Ampere and Ada have no
BAR1 usermode aperture, so there is nowhere to install a doorbell PTE, so the
FB carrier and every SM-authored path are permanently unavailable there — a
property of the silicon rather than a gap to close.

So features are queried, not assumed:

```c
if (mc_feature_supported(ctx, MC_FEAT_XFER_SM))
    mc_memcpy_sm(ctx, dst, src, n);
```

`mc_init_ex()` takes a requested feature mask; anything not requested is
never brought up, which for `MC_FEATURES_BASIC` (host copies and host
registration) skips both carrier VA spaces and the channels they hold.
Availability is *derived* from the
architecture descriptor rather than declared per backend, so adding a backend
cannot forget to update a feature list — there is no feature list.  An
operation whose feature is absent returns `MC_EUNSUPPORTED`.

### Selecting architectures

`MC_ARCHS` names the backends compiled in.  It defaults to every directory
under `mc/arch/`, discovered with a wildcard rather than listed, so adding a
backend really is adding a directory: a hand-maintained list would compile
nothing for a new `mc/arch/<name>/` and the omission would look like the
backend not working.

It drives three things at once — which `mc/arch/<name>/*.c` are compiled, which
`-DMC_HAVE_ARCH_<NAME>` the registry sees, and which cubins are built — so the
source list, the registry table and the embedded kernels cannot disagree.
Trimming it (`-DMC_ARCHS=hopper`) gives a leaner library.  An empty
selection fails at compile time rather than producing a library that detects
nothing.

## Reference — layout and ABI

### Public tiers

- **Stable: `include/mc/mc.h`** and the topic headers it includes.  The
  allocator, copy, stream, event, kernel, pool, pointer, managed-memory and
  device-query calls, the types in `mc_types.h`, and the feature queries in
  `mc_device.h`.
- **Stable: `include/mc/mc_interop.h`.**  Borrowed views of a live context: its
  control, device and UVM fds, its client, device, subdevice and VA-space
  handles, and the GPU UUID.  The context keeps owning all of them; do not
  free or close what you get from it, nor use it after `mc_fini`.
- **Unstable, versioned per release: `include/mc/mcl.h`**, behind
  `MCL_ENABLE_UNSTABLE_API=1`.  `mcl_ioctl` is the choke point through which
  every RM and UVM ioctl libmc issues passes, with a process-wide hook that sees
  and may edit each request.  Sessions are opened, or adopted from an fd and
  client such as a context's.  Raw RM calls take the driver's own structs: alloc,
  free and control, NVOS02 allocation of system memory and OS descriptors, and
  CPU map and unmap.  For UVM, `MCL_IOCTL(uvm_fd, request, params)` issues any UVM
  ioctl with its params struct and returns its `rmStatus`; `mcl_uvm_map_external`
  and `mcl_uvm_unmap_external` are the two halves of a remap.  A UVM fd initialized
  elsewhere, such as a context's, is used as it is.  A consumer compiles against
  the same driver source as libmc.  `mcl_session_open`, `mcl_session_adopt` and
  `mcl_uvm_open` are macros that pass the release of the caller's headers, refused
  with `NV_ERR_NOT_SUPPORTED` unless it is libmc's.  The symbols live in the
  `MCL_<release>` ABI node (see below), so a binary linked against one libmc does
  not load against a libmc built for another.
- **Research, not in the stable ABI: `include/mc/mc_experimental.h`**, behind
  `MC_ENABLE_EXPERIMENTAL` (on by default).  A `-DMC_ENABLE_EXPERIMENTAL=OFF`
  build does not contain them.

Every header marks its entry points `MC_API`; everything else is hidden by
`-fvisibility=hidden` and the version script, which mc/CMakeLists.txt generates
from `mc/libmc.map` with the MCL node named.  The `check-abi` test verifies the
headers and the exported ABI agree and that `mcl_*` is exactly the MCL node,
and the `check-link` test that nothing is left unresolved.

### ABI nodes in `libmc.map`

`libmc.map` is the link-time half of the export contract.  Its nodes:

- **`MC_1.0`** — the first stable node: lifecycle (`mc_init`, `mc_fini`,
  `mc_init_ex`, the feature queries), allocation, pools, managed memory, pointer
  attributes, `mc_memcpy`.
- **`MC_EXPERIMENTAL`** — the research entrypoints of `mc_experimental.h`.  It
  names no parent, because nothing in it is promised.
- **`MC_1.1`** — `mc_interop_gpu_uuid`.
- **`MC_1.2`** — `mc_memcpy_async`, `mc_stream_create`, `mc_stream_synchronize`,
  `mc_stream_query`, `mc_event_create`: the stream and event calls whose
  signatures did not change.
- **`MC_1.3`** — kernels: `mc_module_*`, `mc_launch_kernel`.
- **`MC_1.4`** — `mc_driver_init` and the `mc_device_get_*` queries.
- **`MC_1.5`** — `mc_status_name`.
- **`MC_1.6`** — the stream and event calls that take the context first
  (`mc_stream_destroy`, `mc_event_record`, `mc_event_query`,
  `mc_event_synchronize`, `mc_stream_wait_event`).  They moved here when their
  signatures changed, so a binary linked against `MC_1.2` fails to load instead
  of calling with the wrong arguments.
- **`MC_1.7`** — the allocators, the pool calls that return a pointer or a pool,
  `mc_gpu_va`, `mc_sm_version` and the `mc_interop_*` getters that take an out
  parameter now, `mc_free`, `mc_fini`, `mc_event_destroy` and
  `mc_mem_pool_get_access`, which return a status now, and
  `mc_mem_pool_set_access`, which takes an array of access descriptors now.
  They moved here from `MC_1.0`, `MC_1.1`, `MC_1.3` and `MC_1.6` for the same
  reason.
- **`MC_1.8`** — `mc_memcpy`, which no longer takes a copy agent (as
  `cuMemcpy`), and the primary-context calls (`mc_device_primary_ctx_*`).
- **`MC_1.9`** — the allocators (`mc_malloc_device`, `_host`, `_host_wc`,
  `_pitch`), `mc_host_register` and `mc_interop_rm_vaspace`, which no longer
  take a VA space: the carriers moved to `mc_carrier_*` in
  `mc_experimental.h`.  With them `mc_init_ex`, whose `mc_init_params_t`
  gained its `size`, and `mc_feature_supported` and `mc_feature_name`, whose
  stable features were renumbered (the research ones moved to
  `mc_experimental.h`, from 32).
- **`MCL_<release>`** — the raw tier of `mcl.h`, named after the driver release
  `mc/CMakeLists.txt` fills in from `mc_nv_config.h`.

### Source layout

```
mc/
  include/mc/       public headers (above)
  base/             leaf helpers: sizes, bitmaps, tables, logging, status names
  driver/           RM and UVM ioctl surfaces and the raw tier
  hal/              method encoding and the architecture descriptor
  arch/<name>/      per-architecture code (hopper, ampere = GA100, ampere_ga10x, ada)
  gpu/              the process and its GPUs: mc_driver_init, devices, VA pool
  context/          mc_ctx_t and the context's bring-up and teardown
  memory/           allocations, blocks, pointer queries; pool/ holds the pools
  channel/          a context's channels: bring-up, submission, host waits, engines
  stream/           streams, events, copies, prefetch
  module/           cubin loading and kernel launch
  experimental/     research paths, with their device-side kernels
```

Each directory owns one level of libcuda's object model, and they are listed in
include order: a file includes headers from its own directory or one listed
before it.  The device's two FERMI VA spaces are made with the GPU
(`gpu/init.c`) because libcuda creates them per device at `cuInit`; the carrier
VA spaces the research paths add, which libcuda has no counterpart of, are
theirs (`experimental/carrier_vas.c`); a pool's core sits in `memory/`
because a CUDA pool belongs to a device; channels get their own level because a context's channels are a
fixed pool its streams bind to (the `init/`, `memory/` and `stream/` cards in
libcuda-research).  The context sits below what it owns, as in libcuda, where a
stream, an allocation or a module names its context: `context/context.h`
defines `mc_ctx_t` and holds the levels above only by pointer.  Creating and
destroying a context reaches every level, so `context/`'s sources rank above
all of them; they are the one place that composes the rest.  `experimental/`
ranks above everything: the research paths plug into a context through its
hooks (`mc_ctx_ext_t`), so they may include anything and nothing includes them.
The `include-rules` lint (`cmake/includes.cmake`) enforces the order, and no
include goes up: its `upward` list of exceptions is empty.

There are two include roots: `-Imc/include` exposes only the public headers, and
`-Imc` is the library-internal root.  A translation unit therefore writes
`#include "memory/alloc.h"` or `#include "arch/hopper/qmd_v04.h"`, so the
directory it reaches into is visible at the include site.  Consumers are given
the public root alone and never see a private header.

**Header placement.** Every private header sits beside the source it belongs
to.  An `mc__` prototype lives in the header named after the file that defines
it, or after that file's folder (`cmake/names.cmake`): `memory/block.c` ↔
`memory/block.h`, `gpu/init.c` ↔ `gpu/init.h` or `gpu/gpu.h`.  `mc_` and `mcl_`
names exist only where a public header declares them.

### File map

One line per file.  Headers are listed with the implementation they pair with.

**Public headers (`include/mc/`)**

- `mc.h` — umbrella over the stable topic headers.
- `mc_types.h` — the `MC_API` marker, opaque handles, status codes, transfer agent, VA spaces and optional features.
- `mc_device.h` — driver setup, context lifetime, device queries, feature queries.
- `mc_mem.h` — allocators, host registration, `mc_free`, `mc_memcpy`, address and size queries.
- `mc_mempool.h` — stream-ordered allocation and memory pools, including sharing across processes.
- `mc_pointer.h` — pointer attributes, answered from the allocation table.
- `mc_stream.h` — streams, events and the asynchronous copy.
- `mc_uvm.h` — managed memory: advice, prefetch, discard, and the range queries.
- `mc_kernel.h` — cubin loading, kernel lookup and launch.
- `mc_interop.h` — borrowed views of a live context.
- `mc_experimental.h` — research entrypoints.
- `mcl.h` — the raw driver tier.

**Base (`base/`)**

- `limits.h` — the shared sizes, timeouts and address-space constants, each naming the hardware or ABI constraint it encodes.
- `log.c`, `log.h` — the logging macros, the verbose gate (`MC_VERBOSE`), and the fatal assert.
- `page.h` — the host page size and power-of-two alignment, which both sides of a mapping must agree on.
- `bits.h` — first-fit runs over a bitmap, the placement that blocks and the stream-ordered pool both use.
- `table.h` — growth and search of the context's record arrays: the allocation table, the windows and the blocks.
- `status.c` — the status-code names behind `mc_status_name`.

**Driver (`driver/`)**

- `rm.c`, `rm.h` — the generic RM escapes every driver file builds on: the release check, `NV_ESC_RM_ALLOC`, `NV_ESC_RM_FREE`, `NV_ESC_RM_CONTROL`, the root client, the FERMI VA space object, and `NV_ESC_REGISTER_FD`. `rm.h` includes the three headers below.
- `rm_memory.c`, `rm_memory.h` — RM memory objects and their CPU and GPU mappings: vidmem, host system memory, OS descriptors, the `NV50_MEMORY_VIRTUAL` carriers, and CPU maps.
- `rm_channel.c`, `rm_channel.h` — the channel stack: the TSG, its context share, the GPFIFO channel, the copy-engine and compute objects, GPFIFO scheduling of a channel or a TSG, the GR context-buffer size, and the disable before a teardown.
- `rm_info.c`, `rm_info.h` — device and OS queries that do not change RM's state: the card table, the FB heap, the class list, the GPU id, and fd object export and import.
- `uvm.c`, `uvm.h` — UVM ioctl wrappers: initialization, GPU and VA-space registration, external ranges, channel registration, and free.
- `mcl.c` — the raw tier's implementation: the ioctl choke point and its hook, sessions, and the `mcl_*` entry points over the wrappers above.
- `devnode.h` — the NVIDIA device node paths.

**GPU (`gpu/`)**

- `init.c`, `init.h` — `mc_driver_init` (libcuda's `cuInit`): one RM root client, one UVM fd, and every GPU's objects in libcuda's order; and the accessors (the state lock, the count, lookups) the device queries and contexts read the process state through.
- `state.h` — the process state itself, shared by `init.c`, `acquire.c` and `host_share.c`, with the helpers they use on it.
- `acquire.c`, `acquire.h` — a context taking a GPU (`mc__gpu_acquire`/`_release`: its first asks RM for boost clocks and registers the VA space with UVM, its last undoes both) and a peer link between two GPUs (`mc__gpu_peer_link`/`_unlink`).
- `host_share.c`, `host_share.h` — pinned host memory as the process's: each range duplicated into, and mapped for, every GPU with a context.
- `gpu.h` — `mc_gpu_t`, one GPU's objects as a context borrows them from `mc_driver_init`.
- `device.c` — the `mc_device_get_*` queries, answered from the table `init.c` leaves.
- `device_table.c`, `device_table.h` — pure rules over the per-GPU facts `mc_driver_init` reads once: CUDA ordinals from PCI order and `CUDA_VISIBLE_DEVICES`, and the attribute values. No driver calls.
- `feature.c`, `feature.h` — which features this GPU and build can provide, derived from the architecture descriptor, with dependencies closed transitively.
- `vaspace.c`, `vaspace.h` — the Paper-F1 VA pool (reference-counted) and the device windows.

**Memory (`memory/`)**

- `alloc.c`, `alloc.h` — the allocation table and the allocator surface: `mc_malloc_*`, `mc_host_register`, `mc_gpu_va`, `mc_mem_get_address_range`, and the release `mc_free` ends in.
- `block.c`, `block.h` — the blocks behind device, host and managed allocations, as libcuda packs `cuMemAlloc`, `cuMemAllocHost` and `cuMemAllocManaged`: 2 MiB RM blocks in 512-byte pieces, each mapped at a VA inside a reserved window.
- `advise.c`, `advise.h` — `mc_mem_advise` and `mc_mem_range_get_attribute(s)`, one UVM call per advice, recorded per page in the managed block; the page records advice and prefetch share.
- `pointer.c`, `pointer.h` — `mc_pointer_get_attribute(s)` and `mc_pointer_set_attribute`, under libcuda's rules for refusals and batches.
- `ptr_index.c`, `ptr_index.h` — the process-wide pointer index, a lock-free radix tree after jemalloc's `rtree`.
- `meminfo.c`, `meminfo.h` — `mc_mem_get_info`: the heap's free and total bytes, bounded by the card's dmem cgroup limits over the whole cgroup path.
- `pool/mempool.c`, `pool/mempool.h` — the stream-ordered pool's core: the device default, created pools and imported pools; reservations, chunks and their mapping and growth, peer access, attributes, trim and release, and teardown.  The header is what the stream half, `mc_free` and the context need from the pool.
- `pool/mempool_state.h` — what one pool records, and the constants its files share.
- `pool/mempool_share.c` — a pool's export and import between processes, and a pointer's export.

**Channels (`channel/`)**

- `channel.c`, `channel.h` — the pieces of a UVM channel's bring-up the pool and the carrier shape share (error notifier, engine object, work-submit token, launch arena) and the channel record. A channel is held by its owner: the pool or the research paths' `struct mc_ext`.
- `pool.c`, `pool.h` — libcuda's channel pool, made with the context: a graphics TSG of eight channels in one context share and a copy TSG of four channels per asynchronous copy engine, sharing one GPFIFO+USERD block, one pushbuffer block and one semaphore block (`mc__pool_init/fini`), each graphics channel's launch arena, and which channel a stream takes, by the rule libcuda's choice follows (`mc__pool_pick_gr`, `mc__pool_pick_copy`).
- `engine.c`, `engine.h` — copy-engine selection (`mc__list_copy_engines`), built on RM controls.
- `submit.c`, `submit.h` — submission mechanics: each channel's pushbuffer is a byte ring, each submission reserving the bytes it may write (4 KiB unless it asks for more, up to 32 KiB), and its semaphore counts up by one per submission, so `mc__channel_begin`, `mc__channel_begin_bytes`, `mc__channel_publish`, `mc__channel_retired` and `mc__channel_faulted` keep up to 255 submissions in flight. `mc__ring_doorbell` reaches USERD only through the descriptor's `userd_*` hooks. Waiting is `channel/sync.c`'s.
- `sync.c`, `sync.h` — the host's wait policy: waits for a payload, the timeout and when it counts, fault detection, and the drain at teardown.

**Streams (`stream/`)**

- `stream.c`, `stream.h` — streams and events, as libcuda's. A stream is a place on the context's channel pool: it takes a graphics channel at its first graphics work and a copy TSG's channel at its first larger copy each way, by the pool's pick (`mc__pool_pick_gr`, `mc__pool_pick_copy`), shared with other streams, so creating or destroying one makes no driver call. A wait (`mc_stream_wait_event`) submits nothing: it becomes an acquire at the head of the stream's next submission, and an event carries the waits its stream held. An event is a point on a channel's timeline (`mc_point_t`).
- `memcpy.c` — `mc_memcpy` and `mc_memcpy_async`, routed as libcuda's (`queue_copy`): between host buffers on the CPU; with device or managed memory on both sides, or managed on either, libmc's copy kernel on the graphics channel, loaded at the context's first such copy through the public module calls; host to device inline on the graphics channel up to 24 KiB (`mc__compute_write_inline`), else on the copy TSG to the device; device to host on the copy TSG from it. Also the channel copy `mc_carrier_memcpy` shares.
- `kernels/copy.cu` — the copy kernels, `mc_copy_16`, `mc_copy_4` and `mc_copy_1`, compiled per architecture into the committed `arch/<name>/copy_cubin.h` by `tools/gen_kernel_cubin.sh` (the `kernels` target).
- `prefetch.c`, `prefetch.h` — `mc_mem_prefetch` and the batch calls: an asynchronous `UVM_MIGRATE` that writes the stream's cell of a UVM semaphore pool when done, made at once on an idle stream and by a worker thread on a busy one.
- `pool.c`, `pool.h` — which stream may reuse what, and when: `mc_malloc_async`, `mc_malloc_from_pool_async` and `mc_free_async`, the pending-free and free-later rules, `mc_mem_pool_destroy`, and the synchronize and stream-exit hooks (`mc__mempool_synchronized`, `mc__mempool_stream_gone`).  The pool's core it reads is `memory/pool/mempool.c`.
- `mempool_marks.c`, `mempool_marks.h` — the free markers: each stream's slot in the context's marker block, through which its GPU work reports how many of its frees have run.

**Modules (`module/`)**

- `cubin.c`, `cubin.h` — the cubin reader: ELF sections bounds-checked into kernels, code, shared and constant sizes, and attribute records.
- `module.c`, `module.h` — cubin loading onto the device and `mc_launch_kernel`; per launch it fills a QMD and CB0 slot of the stream's arena chosen by channel ring position.

**Context (`context/`)**

- `context.c`, `context.h` — `mc_init`, `mc_init_ex`, `mc_fini`: borrow a GPU, open its device node, reserve the VA pool, select the engine, bring up VA spaces and channels; teardown in dependency order; `mc_feature_supported`, the features the context brought up.  `context.h` holds `mc_ctx_t`, which names the levels above it only by pointer.
- `free.c` — `mc_free` and `mc_host_unregister`: wait for the context's queued work, as libcuda's `cuMemFree` does, then release.
- `interop.c` — the `mc_interop_*` getters.

**Hardware abstraction (`hal/`)**

- `arch.h` — the per-architecture descriptor: class ids, layout offsets, alignments and capability bits as data, plus the behaviour-hook table, and the channel role enum.
- `registry.c`, `registry.h` — the explicit table of compiled-in backends and pure lookups over it.
- `detect.c`, `detect.h` — identifying the chip (`NV2080_CTRL_CMD_MC_GET_ARCH_INFO`) and checking that the device exposes the classes the chosen backend allocates. Unknown silicon is `MC_EARCH`, not a guess. `MC_ARCH_FORCE=<name>` overrides selection for bring-up and warns loudly.
- `methods.c`, `methods.h` — every GPU method word libmc emits: the CE copy, GPFIFO entries, host semaphores, and the compute setup, invalidate and launch. Pure encoding, golden-byte tested by `tests/unit/mc_methods_test.c`.
- `method_abi.h` — a `_Static_assert` bank, built from the SDK `DRF_*` macros, proving the encodings are shared by the Ampere, Ada and Blackwell classes rather than being Hopper-specific.
- `launch.c`, `launch.h` — the shared-memory carve-out a launch asks for, ported from Mesa NVK's `gv100_get_hw_smem_sizes`, and the launch arithmetic every QMD version shares.

**Architectures (`arch/<name>/`)**

- `hopper/backend.c` — the Hopper (GH100) descriptor, the only backend with a BAR1 usermode aperture.
- `hopper/ops.c` — Hopper's behaviour hooks: the USERMODE allocation (with its BAR0/BAR1 choice), USERD accessors, and the engine policy.
- `hopper/qmd_v04.c`, `qmd_v04.h` — the QMD V04 builder, exposed as the compute ops' `build_qmd`.
- `ampere/backend.c` — the Ampere GA100 descriptor (`AMPERE_COMPUTE_A`), which has no BAR1 usermode aperture.
- `ampere/ops.c` — Ampere's hooks: `AMPERE_USERMODE_A` takes no parameters, the USERD accessors, and the engine policy shared with GA10x and Ada.
- `ampere/qmd_v03.c`, `qmd_v03.h` — the QMD V03 builder, used by Ampere and, through its own compute class, by Ada.
- `ampere_ga10x/backend.c` — the Ampere GA10x descriptor (`AMPERE_COMPUTE_B`, on the A2 / GA107 part); it reports the same architecture id as GA100 and is told apart by `rm_impl_mask`.
- `ada/backend.c` — the Ada (AD10x) descriptor, with its own compute class (`ADA_COMPUTE_A`).
- `<name>/copy_cubin.h` — the architecture's copy-kernel cubin (`stream/kernels/copy.cu`), generated and committed; the descriptor's `kernels.copy`.

**Experimental (`experimental/`)**

- `doorbell.c` — host-authored CE-doorbell demos (`mc_dbell_demo_ring`, `mc_memcpy_gpu_doorbell_ce`): the copy engine writes a token to the BAR1 doorbell aperture through a GPU MMU PTE.
- `compute.c` — compute-launch demos (`mc_compute_doorbell_kernel`, `mc_compute_get_scratch`, `mc_memcpy_gpu_doorbell_sm`): the per-channel compute setup and the host-side launch of the embedded kernels.
- `sm_owner.c` — host glue for the `sm_owner` kernel: the SM-authored CE submission, reached through `mc_memcpy_sm(...)`, and its header `sm_owner.h`.
- `cbuf.c`, `cbuf.h` — constant bank 0 for the two embedded demo kernels, which take a destination VA and a token.
- `ext.c`, `ext.h` — the research paths' hooks into a context (`mc_ctx_ext_t`) and their state in it (`struct mc_ext`): the carrier VA spaces and their copy channels, the BAR1 doorbell PTEs, and the carrier compute channels with the embedded kernels staged for them.
- `carrier_vas.c`, `carrier_vas.h` — the carrier VA spaces and their per-resource carriers.
- `carrier_channel.c`, `carrier_channel.h` — DMA and compute channels in a carrier VA space, and their optional resources (`MC_DMA_*`).
- `carrier.c`, `carrier.h` — carrier memory and copies (`mc_carrier_*`).
- `kernels.c`, `kernels.h` — which embedded kernels an architecture has, by SM version (`mc__kernels_for`).
- `features.c`, `features.h` — the research features an architecture offers in this build (`mc__features_research`), which `gpu/feature.c` adds before closing over dependencies.
- `arch/<name>/kernels.c` — an architecture's embedded kernels, from its generated `*_sass.h` headers: `hopper/` has both, `ampere/`, `ampere_ga10x/` and `ada/` only `store_dword`.

The `*_sass.h` headers are generated by `tools/gen_kernel_sass.sh` from the
cubins; SASS does not port across SM versions, so each architecture carries its
own.  An architecture with no blob cannot offer the features that launch it,
which is a normal state for a backend written before its cubins exist.

**Kernels (`experimental/kernels/`)**

- `store_dword.cu` — one thread, one system-scope store to whatever address it is given. Pointed at a BAR1 doorbell, it shows an SM store can ring one (Hopper-only); pointed at ordinary memory, it is the minimal proof that a kernel launches, which is why Ampere and Ada carry this cubin. `volatile` makes the store lower to `STG.E.STRONG.SYS`.
- `sm_owner.cu` — one SM thread authors an entire CE-channel submission: the method stream, the GPFIFO entry, the USERD GPPut and the BAR1 doorbell, as system-scope strong stores with `membar.sys`. Compiled only for architectures that can ring a doorbell, so Hopper today. `cmake/LibmcKernels.cmake` checks that the cubin contains at least 19 such stores.
- `sm_owner_args.h` — the argument struct the kernel takes as its single parameter, shared by host and device.

**Build**

- `CMakeLists.txt` — the `mc` library, its architecture selection, and the generated ABI.
- `libmc.map` — the version script template; see *ABI nodes* above.

**Reference**

- [`../docs/mc_architecture.md`](../docs/mc_architecture.md) — process, context, VA-space, channel, and submission architecture.
- [`../docs/compute_kernel_launch.md`](../docs/compute_kernel_launch.md) — the compute launch (all backends) and the Hopper-only SM-authored copy chain.

[paper-f1]: https://github.com/maxime-peim/libcuda-research/blob/main/docs/findings.md#paper-f1-va-identity
