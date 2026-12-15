# Compute launch in libmc

libmc can submit a small kernel without `libcuda`. This page gives the
end-to-end chain and the operational constraints. The exact QMD fields and
method words are documented beside their builders: `mc/arch/hopper/qmd_v04.c`,
`mc/arch/ampere/qmd_v03.c`, and `mc/experimental/compute.c`.

## Two claims, with different reach

The public demos establish two increasingly strong claims, and they do **not**
apply to the same hardware:

1. `mc_compute_doorbell_kernel()` (`mc/experimental/compute.c`) submits compute
   work, and a single SM thread writes a token to a mapped scratch cell. This is
   `MC_FEAT_COMPUTE_LAUNCH`. `mc__features_research` (`mc/experimental/features.c`) offers
   it when the backend has compute ops, the build embeds the `store_dword` kernel,
   and the sysmem carrier is available, so it is not gated on Hopper.
2. `mc_memcpy_sm(...)` launches `sm_owner`, which authors another channel's
   copy-engine submission: method stream, GPFIFO entry, USERD `GP_PUT`, and BAR1
   doorbell. This is `MC_FEAT_XFER_SM`, which `mc/experimental/features.c`
   requires together with `MC_FEAT_COMPUTE_LAUNCH` and `MC_FEAT_CE_DOORBELL_RING`.
   The doorbell ring needs a BAR1 usermode aperture, and only the Hopper backend
   sets `usermode_bar1_capable` (`mc/arch/hopper/backend.c`).

The second is not a gap waiting to be closed. Ampere and Ada have no BAR1
usermode aperture: `AMPERE_USERMODE_A` takes no allocation parameters, and the
`bBar1Mapping` field exists only in the Hopper parameters
(`mc/arch/ampere/backend.c`). Without a BAR1 aperture there is no doorbell PTE, no
FB carrier, and no SM-authored submission (the `usermode_bar1_capable` test in
`mc/experimental/features.c:mc__features_research`).

The SM does not perform the copy. It produces CE commands (`mc/experimental/kernels/sm_owner.cu`); PBDMA fetches them and
the copy engine moves the bytes.

Query rather than assume:

```c
if (mc_feature_supported(ctx, MC_FEAT_XFER_SM))
    mc_memcpy_sm(ctx, dst, src, n);
```

## Execution chain

```text
host API
  -> compute-channel pushbuffer
  -> GPFIFO / USERD / VF doorbell
  -> PBDMA fetches the architecture's compute-class methods
  -> scheduler launches one thread from a QMD
  -> thread writes a token, or authors a victim CE submission (Hopper)
  -> victim PBDMA and CE execute the copy
  -> host observes a release semaphore
```

RM creates the compute channel and schedules it. The library builds the QMD, the
constant buffer, the pushbuffer and the GPFIFO entries (`mc/experimental/compute.c`).
GPU scheduling and execution are hardware and firmware responsibilities.

## Descriptor ground truth

The QMD version belongs to the architecture, and the two versions differ
structurally. Ada uses Ampere's V03 builder (`mc/arch/ada/backend.c`).

| | QMD V03 (Ampere, Ada) | QMD V04 (Hopper) |
|---|---|---|
| Size | 256 bytes (64 dwords) | 384 bytes (96 dwords) |
| `SM_GLOBAL_CACHING_ENABLE` | must be set (`mc/arch/ampere/qmd_v03.c`) | not set by `new()` |
| Constant-buffer address | stored unshifted, at bit 1024 | stored `>>6`, at bit 1536 (`mc/arch/hopper/qmd_v04.c`) |
| Program address | at bit 1536 | at bit 1216 |
| Register-count field | `REGISTER_COUNT_V` | `REGISTER_COUNT` |
| `QMD_TYPE` | field does not exist | set to `GRID_CTA` (`mc/arch/hopper/qmd_v04.c`) |

Treating one version as the other, with fields shuffled, produces a QMD that the
scheduler dereferences into the wrong memory. The symptom is a GPU fault, not an
error return; `tests/unit/mc_qmd_test.c` exists to catch this on the host.

**Provenance.** No QMD header past Kepler's `cla0c0qmd.h` ships in the pinned
`open-gpu-kernel-modules` tree, so the builders follow Mesa NVK's
`src/nouveau/compiler/nak/qmd.rs` for the recipe and the `clcXc0qmd.h` headers
Mesa publishes for the bit ranges (`mc/arch/hopper/qmd_v04.c`). Because that is a
transcription rather than a pinned dependency, `tests/unit/mc_qmd_test.c` pins the
result with golden dwords. It compares every non-zero dword of a QMD built from
distinctive inputs against a frozen table, so a moved field, or one field
clobbering another, fails on the host without a GPU.

**Constant-bank offsets are a separate axis.** Where kernel arguments sit in CB0
is a property of the compiled SASS, not of the QMD version. nvcc places them at
`0x210` on sm_90 and at `0x160` on sm_80, 86 and 89 (`mc/experimental/kernels.h`).
The offsets are kernel-table data (`mc_kernel_cb0_t`, one table per architecture
under `mc/experimental/arch/<arch>/kernels.c`). `mc/experimental/cbuf.c` fills CB0
from them. A new architecture's offsets come from `cuobjdump --dump-sass` on its
own cubin.

The embedded kernels' cubin and SASS bytes are committed per architecture
(`mc/experimental/arch/<arch>/*_sass.h`), so a normal build needs no CUDA toolkit.
The `kernels` target regenerates them when CUDA tools are available
(`cmake/LibmcKernels.cmake`). The same file inspects the regenerated SASS and
rejects code generation that weakens the system-scope stores used for
publication; those assertions are per architecture.

## Channel setup and launch

Compute-channel initialization performs a one-time cache invalidation and
programs the shader memory windows (`mc__compute_write_setup`,
`mc/hal/methods.c`). A launch then:

1. fills CB0 with the kernel arguments, at the architecture's offsets
   (`mc__cb0_set_args`, `mc/experimental/cbuf.c`);
2. builds a QMD for the embedded program and its mapped data
   (`mc/arch/hopper/qmd_v04.c`, `mc/arch/ampere/qmd_v03.c`);
3. emits `SET_OBJECT` and the `SEND_PCAS_A` and `SEND_SIGNALING_PCAS2_B` methods
   (`mc__compute_write_launch`, `mc/hal/methods.c`);
4. publishes the GPFIFO entry and rings the compute channel (`mc__ring_doorbell`, `mc/channel/submit.c`);
5. waits on a host-visible completion semaphore (`mc/experimental/compute.c`,
   which waits with `MC_TIMEOUT_MS`).

The compute *class* and the compute *method dialect* are independent. Hopper
allocates `HOPPER_COMPUTE_A` (`0xCBC0`, `mc/arch/hopper/backend.c`) but is driven
with the `NVC7C0_*` methods that `mc/hal/methods.c` uses. `AMPERE_COMPUTE_B`
(`0xC7C0`, `mc/arch/ampere_ga10x/backend.c`) uses the Ampere-B dialect. The
descriptor models the two separately, so one must not be derived from the other.

The source comments identify every field and method (`mc/arch/hopper/qmd_v04.c` gives each field's bit range). The V03/V04 table above is
the exception: it records differences between versions, which no single builder's
comments can state.

## SM-authored copy submission (Hopper)

`sm_owner` receives GPU VAs for a carrier channel's state. One thread writes a
16-dword copy stream, a GPFIFO entry, USERD `GP_PUT`, and finally the BAR1
doorbell (`mc/experimental/kernels/sm_owner.cu`). The stream is the fused single
`LAUNCH_DMA` form, whose flag word is `0x18e` (`mc/hal/methods.c`). Publication
uses system-scope stores and an explicit system fence, so PBDMA cannot observe the
doorbell before the command data (`cmake/LibmcKernels.cmake`).

The sysmem carrier places submission state in host memory. The FB carrier puts
the pushbuffer, GPFIFO and USERD in device memory, so the SM's setup writes stay
on the GPU memory fabric and only the final doorbell is MMIO. The release
semaphore stays sysmem-resident and is polled by the host
(`mc/experimental/sm_owner.c`).

The SM polls the copy engine's release with a `.cg` (GPU-scope, L1-bypassing)
load and orders its publication stores with `__threadfence_system()`
(`mc/experimental/kernels/sm_owner.cu`); the build's SASS check requires both
(`cmake/LibmcKernels.cmake`).

One arch assumption still lives in host code. `patch_cb0` in
`mc/experimental/sm_owner.c` writes the kernel's parameter pointer at a hard-coded
offset, `MC_SMO_OFF_ARGS_PTR` (`0x210`), instead of reading it from the kernel
table. That is correct for sm_90, and the path is unreachable elsewhere because
it needs the BAR1 aperture. A BAR1-capable non-Hopper backend would need that
offset moved into its kernel table.

## Diagnostic evidence

- A wrong GPFIFO entry address produces an MMU fault, reported as Xid 31
  ([GPFIFO reference][gpfifo], section 4). Check the kernel log for Xids after a
  failure; a timeout alone does not attribute it.
- Ampere channel allocation depends on where USERD lives. The runlist entry's
  USERD address field is 8 bits wide on GA100, against 20 bits on GH100, so
  `cap.userd_requires_vidmem` is set on the GA100, GA10x and Ada backends
  (`mc/arch/ampere/backend.c`, `mc/arch/ampere_ga10x/backend.c`,
  `mc/arch/ada/backend.c`), and the reason is given in the comment there.

## Operational constraints

- The verified RM/UVM releases are listed in `compat/nvidia.cmake`
  ; a build targets one of them.
- Compute launch is not Hopper-only. `mc_memcpy_sm` and the doorbell paths are
  (`mc/experimental/features.c`, `mc/experimental/sm_owner.c`).
- `mc_memcpy_sm` requires both allocations in the same carrier VA space
  (`tests/unit/mc_memcpy_sm_test.c`).
- Submission is synchronous. An ordinary copy or stream wait has no timeout and
  returns a fault status (`mc__channel_wait`, `mc/channel/sync.c`). The
  experimental paths that wait on a channel the GPU rings give up with
  `MC_ETIMEOUT` after `MC_TIMEOUT_MS`, 2 s without progress (`mc/experimental/wait.c`).
- Tests need root access to the GPU nodes and `/dev/nvidia-uvm`
  (`tools/run_mc_tests.py`).

## Reproduce

```sh
cmake --preset default && cmake --build build && ctest --preset default
sudo ./build/bin/mc_compute_scratch_demo                     # any supported GPU
sudo ./build/bin/mc_compute_dbell_chain_demo --size 8M       # Hopper only
sudo ./build/bin/mc_sm_owner_demo --size 8M --iters 4        # Hopper only
```

`tests/mc/mc_compute_dbell_chain_demo.c` returns without error where
`MC_FEAT_XFER_SM` is absent; `tests/mc/mc_sm_owner_demo.c` does not check the
feature and fails there. Run the repository matrix with:

```sh
sudo python3 tools/run_mc_tests.py --quick
```

Fewer executed cells on Ampere or Ada is expected; the failure count should be
zero everywhere (`tools/run_mc_tests.py`).

## Source navigation

- `mc/arch/hopper/qmd_v04.c`: QMD V04 (Hopper).
- `mc/arch/ampere/qmd_v03.c`: QMD V03 (Ampere, shared by Ada).
- `mc/experimental/cbuf.c`: constant buffer 0, from the kernel table's offsets.
- `mc/experimental/compute.c`: compute-channel setup and host-authored launch.
- `mc/experimental/sm_owner.c`: host glue for the SM-authored CE path.
- `mc/experimental/kernels/sm_owner.cu`: GPU-side command publication.
- `mc/experimental/kernels/store_dword.cu`: the minimal one-store kernel behind the doorbell experiment and the compute-launch proof.
- `tests/unit/mc_qmd_test.c`: golden QMD bits for both versions, no GPU needed.
- `tests/mc/mc_compute_scratch_demo.c`: scratch-write proof.
- `tests/mc/mc_compute_dbell_chain_demo.c`: SM-to-doorbell chain.
- `tests/mc/mc_sm_owner_demo.c`: end-to-end SM-authored copy.

[gpfifo]: https://github.com/maxime-peim/libcuda-research/blob/dd52b461cfc80f8c5efe6339a4e3516f54ecdadc/docs/gpfifo_pushbuffer_reference.md
