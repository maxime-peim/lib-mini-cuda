# libmc

libmc is a userspace GPU library that drives NVIDIA's RM and UVM interfaces
directly, without `libcuda`, and aims to do what libcuda does, function by
function (`mc/include/mc/mc.h`).

- [Status](parity/status.md): each of libcuda's functions, whether libmc
  is missing it, partial, on par or beyond it, and what blocks it. It is
  computed by `tools/parity.py:compute_status` from `mc/api.tsv`, the cards,
  the twins and the baselines.
- [Beyond libcuda](parity/ledger.md): where libmc exceeds libcuda, each with
  its test, and the ideas not taken up yet (`tools/parity.py:render_ledger`).
- Reference: one page per libcuda function family card. Each page gives the
  function's status, libcuda's documented contract claim by claim with what
  measured it, and libmc's design and remaining differences
  (`tools/docs.py:reference_page`).
- [Examples](examples.md): short programs on the stable API, built from
  `examples/` and run in the integration matrix (`tools/run_mc_tests.py`).
- [Architecture](mc_architecture.md): the layers of the library, how a context
  comes up, and how work reaches the GPU.
- [Compute launch](compute_kernel_launch.md): how libmc builds and submits a
  kernel launch.

Every paragraph of these pages cites the code, test or measurement it
describes, and `tools/docs.py:cmd_lint` (the `docs-lint` test) fails when a
citation stops resolving.
