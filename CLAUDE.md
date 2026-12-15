# libmc contributor guide

`libmc` is the standalone userspace library extracted from
[`libcuda-research`](https://github.com/maxime-peim/libcuda-research). This
repository owns the library, integration demos, unit tests, and its exact
driver-source dependency. The research repository owns the instrumented
driver, captures, trace tools, and protocol notes.

## Compatibility contract

- This revision is verified against every upstream NVIDIA release from
  595.44.02 through 620.85.02, listed in `compat/nvidia.cmake`
  (`MC_NVIDIA_VERIFIED`); 610.43.02 is the default. Verified means
  the `check-drivers` target passes for it: the library builds and the host gates
  pass against that release's source. Hardware runs are recorded per board and
  release in the README; do not claim one that did not happen. A binary still
  runs only on the release it was built for.
  Supported architectures are Hopper, Ampere GA100 (`mc/arch/ampere`), Ampere
  GA10x (`mc/arch/ampere_ga10x`) and Ada, each verified on hardware. Blackwell is
  designed for but not implemented. Note GA100 and GA10x report the same
  architecture id and are told apart by `rm_impl_mask`, so a new backend
  sharing an architecture must narrow both masks.
- Not every architecture provides every feature, and that is a property of the
  silicon rather than a gap. Everything but Hopper lacks a BAR1 usermode
  aperture, so no doorbell PTE, so no FB carrier and nothing SM-authored.
  Query with `mc_feature_supported()`; never assume from the driver version.
- `third_party/open-gpu-kernel-modules` is pinned to the default release's
  official source; every other verified release is fetched with
  `cmake -DVER=<release> -P cmake/fetch_driver.cmake`, which refuses a tree that is not at the
  upstream commit recorded in `compat/nvidia.cmake`. Do not silently build
  against another driver revision: an `NVIDIA_SRC` release outside the
  verified set is refused unless `-DMC_ALLOW_UNTESTED_DRIVER=ON` is given, and
  then it warns.
- Private RM and UVM interfaces are version-specific. libmc compiles against
  the target release's own headers, so struct layouts follow the release. A
  source-level difference between releases (a field one release has and
  another lacks) is handled by a feature probe in `tools/nvidia_conftest.sh`
  and an `#if MC_NV_HAVE_*` at the point of use, never by comparing version
  numbers. Add one probe per difference; the `check-conftest` test checks the
  generator. Probes are used only in `mc/driver/` (and the unit tests of its
  wrappers); the `check-compat` test, part of `ctest`, enforces that.
- A header that a newer release drops is not an interface difference. Class
  method offsets are fixed by the hardware, so take them from a class header
  every verified release still ships (the compute invalidates come from
  `clc6c0.h`) rather than adding a probe.
- The verified set is a window, not a history. Adding a release updates
  `MC_NVIDIA_VERIFIED` and its commit, probes, tests and release
  documentation together, and the `check-drivers` target must pass for every listed
  release. Dropping one deletes the probes only it needed: `check-drivers`
  names any probe that reads the same on every listed release.

## Implementation invariants

- Use `NVOS64_PARAMETERS`, not the legacy NVOS21 form, for RM allocation.
- Build NVIDIA bit fields with the SDK `DRF_*` macros. Do not replace them with
  handwritten shifts and masks.
- Format `NvU64` values with `NvU64_fmtx`; use `ULL` for 64-bit constants.
- UVM-managed memory follows the UVM external-range path. Do not substitute a
  non-UVM `NV04_MAP_MEMORY_DMA` route.
- UVM host mappings obey the Paper-F1 invariant: CPU VA equals GPU VA. Preserve
  the anchored VA-pool design.
- `FERMI_VASPACE_A` used with UVM must be externally owned.
- Submission order is pushbuffer, GPFIFO entry, USERD GPPut, then doorbell.
  Preserve the existing fence discipline.
- The work-submit doorbell is at `+0x90` in the mapped USERMODE window. This is
  now `lay.vf_doorbell_offset` in each architecture descriptor, and
  `tests/unit/mc_arch_desc_test.c` asserts every backend agrees — state it per
  backend rather than reintroducing a shared constant.
- The CE channel deliberately selects a non-GRCE LCE and uses its COPY engine
  consistently for the TSG and channel. Do not reintroduce the historical RM
  engine-lookup patch as a prerequisite.
- A channel's USERD must satisfy the architecture's runlist-entry address
  width. `NV_RAMRL_ENTRY_CHAN_USERD_PTR_HI_HW` is 8 bits on GA100 against 20 on
  GH100/GB10B, so Ampere and Ada must place USERD in vidmem — a host physical
  address does not reliably fit under 2^40. That is `cap.userd_requires_vidmem`;
  `tests/unit/mc_userd_addr_test.c` checks each backend's flag against the
  header it comes from.
- Changes to a kernel under `mc/experimental/kernels/` or `mc/stream/kernels/` must retain
  the generated-SASS assertions in `cmake/LibmcKernels.cmake`, which are per-architecture and
  cover every kernel, not just `sm_owner.cu`. Review the disassembly when store or fence code
  changes.
- Constant-bank offsets for kernel arguments belong to the compiled SASS, not
  to the QMD version: nvcc places them at `0x210` on sm_90 and `0x160` on
  sm_80/86/89. Read them from `cuobjdump --dump-sass` for the architecture's own
  cubin and record them in its kernel table
  (`mc/experimental/arch/<arch>/kernels.c`). Never carry another
  architecture's over.
- Before adding an ioctl or changing a GPU command bit field, establish its
  value from the pinned driver headers or a checked-in research capture. QMD
  layouts are the documented exception: no QMD header past Kepler's
  `cla0c0qmd.h` ships in the pinned tree, so V03 and V04 follow Mesa NVK
  (`src/nouveau/compiler/nak/qmd.rs` plus the `clcXc0qmd.h` headers Mesa
  publishes). Cite the NVK construct you mirrored, and pin the result with
  golden bits in `tests/unit/mc_qmd_test.c` rather than trusting the transcription.
- A value taken from one machine (a libcuda capture, a board, a host) rather
  than from the release's headers or the running system opens its comment with
  `measured: <board> <release>; varies with <dependency>`. The
  `measured-values` lint checks the form and lists every such value: the list
  to re-measure on new hardware. Prefer reading the value from the system, as
  libcuda does, when it can be.

## Verification

`tools/gate.sh` runs every gate below in order: host build, ctest and
format-check; `check-drivers`; the integration matrix on the loaded driver; and
the parity twins (`tools/parity.py check`), the last two on both the default
and the stable (`MC_ENABLE_EXPERIMENTAL=OFF`) build. Each commit must pass
`tools/gate.sh --quick` (the default build only: no `check-drivers`, no stable
build); the full gate runs once a family is finished, before its review. Each
step prints how long it took. `--host-only` stops before the GPU, `--skip-drivers` skips `check-drivers`, and
`--gpu-only` runs only the GPU step (it needs a default build, for the Python
bindings), for a rented GPU once the host steps have passed elsewhere. Run the gate with
two GPUs visible (`CUDA_VISIBLE_DEVICES=1,0` here): libcuda's results depend on
how many it sees.

The libcuda comparison lives here, not in libcuda-research, which knows nothing
of libmc. Each twin, `tests/parity/twins/<family>/<probe>.c`, is a research
probe rewritten against libmc. What libcuda did in it on a board is
`tests/parity/baselines/<board>-<driver>/<family>/<probe>.libcuda`, exported
once with research's `parity export` and cited by commit, GPU and driver.
`tools/parity.py check` compares against the set whose exports name the
visible GPUs and the loaded driver, and fails, naming the gap, when none does:
export the probes on that board from research rather than borrow another
board's set. A card's difference holds on every set unless its entry names
some (``- gap `label` on a2-615.71.09: ...``). A gap only a later
family can close names it (``- gap `label` (waits: module): ...``); families
go in `FAMILY_ORDER` (`tools/parity.py`), the one in progress is
`tests/parity/FAMILY`, and once that moves past the named family the card no
longer parses until the gap is closed or restated. A function libmc does not
implement yet whose card says `waits: <family>` in its front matter is listed
as waiting, under the same rule. The module twins' kernels
are compiled for every enabled architecture at build time
(`tools/embed_cubins.py`), so a twin loads its GPU's own cubin; without nvcc
those twins are not built. `tests/parity/twins/tracer.c` records the twin's
driver calls, and `tools/parity.py` holds them to that set's `regress.json`
and the results to the cards (`tests/parity/cards/<family>/<function>.md`,
`## Differences`). To take a new measurement, export the probe in research, commit
it there, and adopt it with `tools/parity.py pin` (`--adopt <set>/<family>/<probe>` for a
new baseline); never edit a `.libcuda` file by hand. `tools/parity_trace.py` must read the same struct fields as research's
decoder, which its `COMPARED` table records. Likewise `tools/parity.py`'s
`BOARD` names the board states research's `harness/runner.py` records (ECC
today); a probe measured in another state is not compared, so restore the
state or re-export, and add a state to both tables when one is found to
change libcuda's behaviour. A probe with kernels is compared only when the
twin's cubins come from the nvcc release its export names (`, nvcc <release>`,
read from each cubin's `.note.nv.tkinfo` on both sides): build with that
toolkit or re-export. The GPU work a section submits is compared under
gVisor: `tools/parity_gvisor.sh` runs the twins through research's sandbox
runner, as `parity run --gvisor` runs the probes.

What the comparison holds, and the tools that hold it:

- libmc pins research by commit: `catalog.json` names the research commit it
  was exported at. A baseline is research's export (`exports/<board>-<driver>/`)
  at that commit, as it is: `tools/parity.py research` (in every gate, which
  requires a research checkout) fails on a baseline or a `catalog.json` that is
  not research's own there, whatever research's working tree holds. `tools/parity.py
  pin` adopts a newer research commit: the catalog exported there and the
  baselines copied from there. Research exports libmc has not adopted yet are
  listed, and so are research commits past the pin.
- A probe is exported on every baseline set, or that set's `EXEMPT` names it
  with the reason (a second GPU the board lacks). STATUS shows, per function,
  the boards its probes are compared on and how many claims are measured.
- A function rests on a passing run on each of those boards: `check`, run
  unfiltered with nothing skipped, writes the set's `verified.json` (a digest
  of `mc/`, the twins, the cards and the set's baselines), and status blocks
  where it is missing or stale. The gate writes it for the loaded board and
  accepts that change to the tree; stage it with the commit.
- A twin runs every section of its probe; a missing one fails `check`. In the
  sections an `intended` or `timing` entry excuses, libmc's own calls are
  pinned in the set's `excused.json` (`check --record`); a `timing` entry
  names one exact label and lists the results it may give (`expects `A | B``).
- An export names the `CUDA_VISIBLE_DEVICES` it ran with; `check` compares
  only under the same value, and the gate fails a run that skipped a twin
  (`--no-skips`) or lacks the tools' ctests (uv).
- The pre-commit hook takes a full gate's pass for a commit that moves
  `tests/parity/FAMILY`. A rebase or a cherry-pick makes trees no hook saw:
  run `tools/verify_stamps.sh` (default `main..HEAD`) before a push or a merge.

Run the host build and unit gates with:

```sh
cmake --preset default && cmake --build build && ctest --preset default
cmake --build build --target format-check
```

Code follows STYLE.md; the include, style, naming and doc-name lints run under
`ctest`, and `format-check` adds clang-format. Run the `format` target rather than
hand-aligning, and do not loosen a lint to make code pass it.

The Python bindings (`build/python/libmc.py`) are generated per build by
`tools/gen_python_bindings.py`; never commit or hand-edit them. A header a Python
caller needs goes in the generator's `NV_HEADERS`. If the generator reports a
layout mismatch, fix the generator rather than the check.

The integration matrix (`sudo python3 tools/run_mc_tests.py`) runs on any
supported architecture with the matching loaded driver. Official modules of
any verified release are sufficient, with libmc built for that release. When
using the instrumented `libcuda-research` modules for an `mc_memcpy_sm` run, load
them with `nv_dbell_disable_intercept=1`. The `check-drivers` target runs the host
gates against every verified release.

The matrix asks the GPU what it can do — via `mc_features_demo --porcelain` —
and reports a cell whose feature is absent as `SKIP`, not `FAIL`. A GPU
exercising less of the matrix is expected; a *failure* is not. Two rules follow
for anyone adding to it:

- Give a new cell a `requires` tuple naming the `mc_feature_name()` values it
  needs. Without one it runs everywhere and fails on hardware that cannot
  possibly run it.
- If a test skips only part of its own work and still does real testing, do not
  let its output contain "unsupported" or "unavailable on this gpu". The
  harness's fallback heuristic matches those substrings anywhere in the output
  and discounts the whole cell.

Keep architecture claims linked to the evidence in `libcuda-research`; do not
present an experimental workaround as a current requirement after the code path
has changed. Say which silicon a measurement came from — H100 SXM5, A100 SXM4
and L4 are not interchangeable, and PCIe generation alone changes the ceiling.
