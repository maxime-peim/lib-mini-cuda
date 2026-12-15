# libmc

[![Contributor-Covenant](https://img.shields.io/badge/Contributor%20Covenant-2.1-fbab2c.svg)](CODE_OF_CONDUCT.md)
[![Maintainer](https://img.shields.io/badge/Maintainer-Cisco-00bceb.svg)](https://opensource.cisco.com)

`libmc` (lib mini-cuda) is a small CUDA-runtime-like library built directly on NVIDIA's raw RM
and UVM interfaces. It does not link against `libcuda` or `libcudart`, and it
does not aim to reimplement them.

It exists to reach something the CUDA stack does not expose.

## A GPU thread that starts its own DMA

On Hopper, `libmc` can have **a single SM thread issue a copy-engine
transfer**, with no host involvement between the launch and the data moving:

```c
/* One SM thread authors this copy's entire submission, on the GPU. */
mc_memcpy_sm(ctx, dst, src, n);
```

That thread writes another channel's pushbuffer method stream, publishes its
GPFIFO entry, advances USERD `GP_PUT`, and finally rings that channel's BAR1
doorbell — from device code. PBDMA wakes up and the copy engine moves the bytes.

Two things this deliberately does *not* claim. The SM does not perform the
copy: it is the **producer of copy-engine commands**, and dedicated DMA
hardware still does the moving — which is the point, since the SM stays free.
And this is not device-side `cudaMemcpyAsync`, which is a request handed back
to the driver's scheduling machinery; here the command stream and the doorbell
write are authored by the thread itself.

Getting there needs the command formats, the GPFIFO and USERD layouts, and a
doorbell page mapped where a kernel can store to it. A library that goes
through `libcuda` has none of those; that is why `libmc` does not.

### Why Hopper and later

The doorbell has to be reachable from device code, which means a BAR1-mapped
usermode aperture to install a PTE against. `HOPPER_USERMODE_A` and
`BLACKWELL_USERMODE_A` take the parameter struct that selects one;
`AMPERE_USERMODE_A` is `RS_NONE` and has no such concept, so Ampere and Ada
cannot do this on any driver. It is a property of the silicon, not a gap in the
library — so ask rather than assume:

```c
if (mc_feature_supported(ctx, MC_FEAT_XFER_SM))
    mc_memcpy_sm(ctx, dst, src, n);
```

Implemented and verified on H100 today. Blackwell has the aperture but no
backend yet.

Everything else `libmc` does — host-authored copies, the allocators, the VA
spaces — works on every supported architecture and is the ordinary path.

## Provenance

The project grew out of the tracing and reverse-engineering work in
[`libcuda-research`](https://github.com/maxime-peim/libcuda-research). Every
bit-exact behaviour here was established by capturing what `libcuda` does
against an instrumented driver, not by guessing. This repository contains the
reusable library, its tests, and the exact NVIDIA source dependency needed to
compile it; the research repository remains the home of the instrumented
driver, trace tooling, captures, and protocol notes. Probe and card names
elsewhere in this repository, such as `probes/memory/mem_pointer`, name paths
in that repository.

## Compatibility

This revision is verified against every upstream NVIDIA driver release from
**595.44.02** through **620.85.02** (`MC_NVIDIA_VERIFIED` in
`compat/nvidia.cmake`; **610.43.02** is the default), with backends for
**Hopper**, **Ampere GA100**, **Ampere GA10x** and **Ada**. Verified means the
library builds and passes the host gates against each release's source
(the `check-drivers` target); the hardware each release has run on is listed under
*Layout* below. Private RM/UVM interfaces are not stable APIs, so libmc
is compiled against the official `open-gpu-kernel-modules` source of the
release it will run on, and a build runs only on that release. At runtime,
`mc_init()` verifies the loaded driver version before allocating RM objects
and returns `MC_EVERSION` on a mismatch, then identifies the GPU and selects
its backend, returning `MC_EARCH` for a chip it does not support.

Architectures differ in what they can offer, and the difference is in the
silicon rather than in the library — see *Why Hopper and later* above. Query
with `mc_feature_supported()`; a feature that is absent returns
`MC_EUNSUPPORTED` rather than failing deep inside a submission.

`mc_memcpy_sm` is declared in `mc/mc_experimental.h` and needs the default
build: `-DMC_ENABLE_EXPERIMENTAL=OFF` produces a library that does not contain
the research paths at all. There the function and its header are absent, and
`mc_feature_supported()` reports `MC_FEAT_XFER_SM` as unavailable.

## Build

```sh
git clone --recurse-submodules --shallow-submodules \
  https://github.com/maxime-peim/libmc.git
cd libmc
cmake --preset default
cmake --build build
ctest --preset default
```

The library lands in `build/lib`, the demos in `build/bin`, and `ctest` runs the
unit tests, the host gates (`check-conftest`, `check-compat`, `check-abi`,
`check-link`), the code-style lints of [STYLE.md](STYLE.md) and the Python
binding tests. The `stable` preset builds without the experimental research
paths into `build-stable`.

The normal build uses the committed per-architecture kernel bytes and does not
require the CUDA toolkit. Regenerating them needs `nvcc` and `cuobjdump`; SASS
does not port across SM versions, so each architecture compiles its own.

The host-only tests run without a GPU, and cover more than the version
contract: chip detection, feature derivation, method streams, QMD layouts and
the USERD address-width rules are all checked on the host. Running the
integration demos requires root access to the GPU nodes (`/dev/nvidia*`, `/dev/nvidiactl`) and
`/dev/nvidia-uvm`, plus kernel modules of the release libmc was built for.
For example:

```sh
sudo ./build/bin/mc_demo
```

`examples/` holds short programs on the stable API (device listing, copies,
streams and events, stream-ordered allocation, a kernel launch); each builds as
`build/bin/example_<name>` and runs in the integration matrix.

### Other driver releases

libmc compiles against the driver source of the release it will run on.
`tools/nvidia_conftest.sh` probes that source for the few interface
differences between releases and writes `build/mc_nv_config.h`, which every
library file is compiled with.

The submodule is the default release. To build for another verified release,
fetch its source (pinned to the upstream commit recorded in
`compat/nvidia.cmake`) and point `NVIDIA_SRC` at it:

```sh
cmake -DVER=615.71.09 -P cmake/fetch_driver.cmake
cmake -B build-615 -DNVIDIA_SRC=third_party/nvidia/615.71.09
cmake --build build-615 && ctest --test-dir build-615
```

`cmake --build build --target check-drivers` builds the library and runs the
host gates against every verified release in turn, each in its own tree under
`build/drivers/`. `-DVER=all` fetches every release.

To build for a release outside the verified set, such as one newer than this
revision, point `NVIDIA_SRC` at its official source and opt in:

```sh
git clone --depth 1 --branch <release> \
  https://github.com/NVIDIA/open-gpu-kernel-modules.git ../ogkm-<release>
cmake -B build-new -DNVIDIA_SRC=../ogkm-<release> -DMC_ALLOW_UNTESTED_DRIVER=ON
cmake --build build-new && ctest --test-dir build-new
```

The result runs only on that exact release (the runtime version check is
unchanged), and nothing about it has been verified by this revision.

### Devices

`mc_driver_init()` is libcuda's `cuInit`: it builds the process state for every
GPU once, and the device queries read it. `mc_device_get_count()` and the
`mc_device_get_*` queries (name, PCI bus id, UUID, total memory, attribute)
answer by CUDA ordinal. Ordinals follow PCI order and honour
`CUDA_VISIBLE_DEVICES`, as libcuda's do.

`mc_init()` retains ordinal 0's primary context, as a libcuda program's
first runtime call does: one context per device, shared by every caller,
with what a libcuda program has (host copies, host registration, kernel
launch). `mc_device_primary_ctx_retain(&ctx, dev)` and its release, reset and
state calls are libcuda's `cuDevicePrimaryCtx*`. A context of your own, on
any GPU and with any features, including the research paths, comes from
`mc_init_ex`, libcuda's `cuCtxCreate`:

```c
mc_init_params_t p = { .size = sizeof p, .device = 1, .features = MC_FEATURES_BASIC };
mc_ctx_t *ctx;
mc_init_ex(&ctx, &p);
```

Several contexts may be open at once, on one GPU or on several. Each one owns
its allocations, streams and channels; the process state and the Paper-F1 VA
pool are shared.

### Streams

`mc_memcpy_async` queues a copy on a stream and returns at once. Each stream is
a channel of its own, on the next copy engine in turn, so copies on different
streams run concurrently; events order work across streams on the GPU without
blocking the host.

```c
mc_stream_t *a, *b;
mc_event_t *ev;
mc_stream_create(ctx, &a);
mc_stream_create(ctx, &b);
mc_event_create(ctx, &ev, MC_EVENT_DEFAULT);
mc_memcpy_async(ctx, dev, host_in, n, a);
mc_event_record(ctx, ev, a);
mc_stream_wait_event(ctx, b, ev);           /* b waits for a on the GPU */
mc_memcpy_async(ctx, host_out, dev, n, b);
mc_stream_synchronize(ctx, b);
```

On an A2 with driver 615.71.09, a 64 MiB H2D on one stream and a 64 MiB D2H
on another take 11.91 ms against 21.11 ms back to back (1.77x); libcuda
measures the same on that board, 11.91 ms against 21.12 ms. Streams use the
copy engines libcuda uses there, COPY2 and COPY3. `mc_stream_demo` checks the
cross-stream wait and a queue deeper than a channel's ring.

### Transfer bandwidth

Median of three launch means per cell, each launch moving roughly 60 GiB, with
the arm order rotated to spread machine drift. `mc_init()` requested boost
clocks; clocks were not locked. Measured on H100 PCIe with driver 610.43.02,
the research log's scope (the note does not record the board per run). GB/s:

| Transfer | libmc D2H | CUDA D2H | libmc H2D | libmc H2D WC | SM-authored D2H |
|---|---:|---:|---:|---:|---:|
| 4 MiB | 31.3 | 35.7 | 42.8 | 49.7 | 35.1 |
| 64 MiB | 53.9 | 53.5 | 55.1 | 55.1 | 53.5 |
| 256 MiB | 55.1 | 52.9 | 55.1 | 55.2 | 54.9 |
| 1 GiB | 55.5 | 55.4 | 55.5 | 55.5 | 55.4 |

From 64 MiB upward libmc and CUDA agree within the run-to-run spread, and
SM-authored submission adds no measurable bulk-transfer cost. Write-combined
host memory improved consistency at 4 MiB but did not change the bulk plateau;
CPU reads from that mapping remain extremely slow.

Short benchmarks can measure clock ramp rather than transfer capability. At
4 MiB, 100 iterations of H2D gave 21.9 GB/s mean and 24.0 peak, while 20,000
iterations gave 42.0 mean and 51.6 peak. Scale the iteration count so startup
is a small fraction of the bytes moved. Single copies are limited to
`UINT32_MAX` bytes by the 32-bit `NVC8B5_LINE_LENGTH_IN` field, and larger
requests return `MC_EINVAL`.

Timing detail for the 4 MiB case and the clock-state caveats are in
[`docs/mc_architecture.md`](docs/mc_architecture.md#measurements).

### Kernels

`mc_module_load_data` loads a cubin built by `nvcc -cubin -arch=sm_XX` for this
GPU (`mc_sm_version` says which), and `mc_launch_kernel` queues a launch on a
stream. A stream's launches and copies run in order, the launch on a compute
channel the stream creates on first use.

```c
mc_module_t *mod;
mc_function_t *f;
void *args[] = {&da, &db, &dc, &n};
mc_module_load_data(ctx, image, len, &mod);
mc_module_get_function(mod, "vec_add", &f);
mc_launch_kernel(f, n / 256, 1, 1, 256, 1, 1, 0, stream, args);
```

Static and dynamic shared memory and barriers are supported. A kernel that
needs local memory (a stack or spills), a module with `__device__` globals,
relocations or constant banks beyond bank 0 is refused with `MC_EUNSUPPORTED`.
Each stream's kernels run on a TSG of their own, so kernels on different
streams are not yet scheduled side by side the way libcuda's shared TSG
allows. `mc_kernel_demo` passes on an A2 (sm_86) with driver 615.71.09; the
Hopper, A100 and Ada paths are built and unit-tested but not yet run.

A kernel that faults reports libcuda's status: `MC_EILLEGAL_ADDRESS` for an
MMU fault, `MC_ELAUNCH_FAILED` for anything else. libcuda then fails the whole
context. libmc fails only the faulted stream and the work that waits on it,
whether queued behind it on the stream or on another stream through an event.
The context and its other streams carry on.

### Python

When `uv` is installed, the build also generates `build/python/libmc.py`. It
holds ctypes bindings for the public API, both tiers, and for the driver structs,
classes, controls and status codes of the release the build compiled against.
`tools/gen_python_bindings.py` generates it from the headers with a pinned
libclang. The module is a build product, not a committed file: like the
library, it is valid for one driver release only. The generator, and the module
again when it is imported, check every struct's ctypes layout against C's.

```sh
sudo PYTHONPATH=build/python python3 tests/python/mc_python_demo.py
```

`mcl_session_open`, `mcl_session_adopt` and `mcl_uvm_open` pass the module's
`NV_VERSION_STRING`, as the C macros do. Function-like macros such as `DRF_DEF`
are not bound: a `hi:lo` bit range is a `(hi, lo)` tuple instead.

## Layout

- `mc/include/mc/mc.h` — the stable public API: an umbrella over the topic headers
  (`mc_types.h`, `mc_device.h`, `mc_mem.h`, `mc_mempool.h`, `mc_pointer.h`,
  `mc_stream.h`, `mc_uvm.h`, `mc_kernel.h`). Consumers include `mc.h`; the topic
  headers may be included directly.
- `mc/include/mc/mc_interop.h` — stable, borrowed views of a live context's fds,
  handles and GPU UUID.
- `mc/include/mc/mcl.h` — the raw driver tier. Unstable and versioned per
  driver release: it needs `MCL_ENABLE_UNSTABLE_API=1`, and its symbols live in
  an `MCL_<release>` ABI node.
- `mc/include/mc/mc_experimental.h` — research entrypoints, present only in a
  build with `MC_ENABLE_EXPERIMENTAL` (on by default). Not part of the stable
  ABI.
- `mc/` — library implementation, one directory per owner with each header
  beside its source: `base/` (leaf helpers), `driver/` (RM and UVM ioctl
  surfaces), `hal/` (method encoding and the architecture
  descriptor), `arch/<name>/` (per-architecture code — `hopper`, `ampere` =
  GA100, `ampere_ga10x`, `ada`), `gpu/` (process, devices, VA spaces),
  `memory/` (allocations and pools), `channel/`, `stream/`, `module/`,
  `context/`, `experimental/` (research paths, with their device-side
  kernels). `mc/README.md` gives the order and a file map.
- `tests/mc/` — integration demos and benchmarks
- `tests/unit/` — host-only ABI and selection tests
- `tests/parity/` — the libcuda comparison, run by `tools/parity.py`: the
  twins (`twins/`, libcuda-research's probes rewritten against libmc), what
  libcuda did in each on a board (`baselines/<board>-<driver>/`), and the cards
  of known differences (`cards/`, gathered in `LEDGER.md`)
- `tests/python/` — tests of the Python bindings and a demo of both tiers
- `tools/run_mc_tests.py` — integration-test matrix runner
- `tools/gen_python_bindings.py` — generator of the Python bindings
- `docs/` — concise architecture and compute-launch guides
- `third_party/open-gpu-kernel-modules/` — NVIDIA source submodule, default release
- `third_party/nvidia/<release>/` — other verified releases, from `cmake/fetch_driver.cmake`

Start with [`mc/README.md`](mc/README.md) for the API and constraints. The
implementation is intentionally experimental: it writes GPU command streams and
doorbells directly. It has been exercised on H100 SXM5, H100 PCIe, A100 SXM4
(80 GB and 40 GB), L4 and A2 on driver 610.43.02, and on A2 on 615.71.09. Those
are not interchangeable — H100 SXM5 and H100 PCIe differ in link and clocks, and
each board's link width and PCIe generation set a different transfer ceiling, so
compare a number only against one from the same board.

## License

The `libmc` sources are MIT licensed, see [`LICENSE`](LICENSE). The NVIDIA submodule retains NVIDIA's
original license terms. See [`NOTICE`](NOTICE).

## Contact

Maxime Peim - [maxime.peim@gmail.com](maxime.peim@gmail.com)
