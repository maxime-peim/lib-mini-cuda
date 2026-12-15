# interop: peer access, IPC, fabric, external memory, graphics

libcuda's side of this family (what libcuda does, measured) is libcuda-research's `cards/interop/README.md`.

## How libmc detects and gates each feature

libmc already has the mechanism: `mc_feature_supported(ctx, feature)` over the
`mc_feature_t` enum in `mc/include/mc/mc_types.h`, with
`mc_init_params_t.features` choosing what to bring up. The stable enum has 3
entries today (the research features are numbered from 32 in
`mc_experimental.h`) and a 64-bit mask, so there is room. Proposed additions,
appended before `MC_FEAT_COUNT` (the enum is public, so existing values do not
move):

| flag | set when at `mc_init` | cards |
|---|---|---|
| `MC_FEAT_PEER_ACCESS` | some peer has `ACCESS_SUPPORTED` = 1 | peer |
| `MC_FEAT_IPC` | the driver accepts the fd export controls | ipc |
| `MC_FEAT_EXTERNAL_MEM_FD` | `OPAQUE_FD` import self-test passes | external_memory |
| `MC_FEAT_EXTERNAL_SEM_FD` | a semaphore import succeeds (self-test) | external_semaphore, external_semaphore_signal |
| `MC_FEAT_FABRIC_MEM` | `HANDLE_TYPE_FABRIC_SUPPORTED` = 1 | external_memory (fabric) |
| `MC_FEAT_MULTICAST` | `MULTICAST_SUPPORTED` = 1 and granularity query passes | multicast |
| `MC_FEAT_LOGICAL_ENDPOINT` | proposed; no measured signature yet | logical_endpoint |
| `MC_FEAT_GL_INTEROP` | `cuGLGetDevices`-equivalent finds a GL device | gl, graphics_resource |
| `MC_FEAT_EGL_INTEROP` | an EGL display opens | graphics_resource, egl_stream |
| `MC_FEAT_VDPAU_INTEROP` | a VdpDevice is available | vdpau |

Rules:
- Attribute-based flags read the device attribute at `mc_init`. Self-test flags
  run one harmless call and record the status. A flag is set only when both agree.
- The `mc` functions return `MC_EUNSUPPORTED` when a flag is off, or the status
  libcuda returns where the card's test compares them. They never fall through to the driver.
- The A2 sets `MC_FEAT_PEER_ACCESS` and `MC_FEAT_EXTERNAL_MEM_FD`. Every other flag
  is off on the A2, which is the expected result.

## mcl versus mc

- **`mcl`** (`mc/include/mc/mcl.h`, unstable raw tier): one wrapper per driver
  call, status as returned. Peer enable's `UVM_ENABLE_PEER_ACCESS`, the fd
  controls, and `NV00FD`/`NV00F1` attach calls belong here. `mcl_rm_alloc` and
  `mcl_uvm_map_external` exist.
- **`mc`** (stable tier): the libcuda-equivalent behaviour. Keeps the per-pair peer
  flag, the IPC handle table, the external-memory range table, the graphics
  resource table, and returns the same statuses as libcuda except where a card
  says otherwise (for example, `CUDA_ERROR_UNKNOWN` becomes a specific code).
- GL, EGL and VDPAU stay out of the core library. They load at run time from the
  caller's display (`gl.md`, `egl_stream.md`, `vdpau.md`).

## Ordered implementation plan

1. `mc` peer access: `mc_peer_enable`/`disable` with the per-pair flag, and the
   attribute table from `NV2080_CTRL_CMD_GET_P2P_CAPS`. Test on the two A2s.
2. Fd export and import wrappers in `mc/driver/` (`EXPORT_OBJECTS_TO_FD`,
   `GET_EXPORT_OBJECT_INFO`, `IMPORT_OBJECTS_FROM_FD`), then `mc_import_external_memory`
   and `mc_external_memory_buffer` on `OPAQUE_FD`. Test with a `cuMemCreate`-style
   allocation exported from the same process and from a second process.
3. External semaphores: import with the fd check, return the RM status, and the
   signal and wait pair on the stream (depends on the `stream` family).
4. IPC: measure the handle exchange first (one probe more, see open questions in
   `ipc.md`), then `mc_ipc_*` with the same-process refusal.
5. Graphics: one resource table, then GL and EGL registration, then VDPAU if wanted.
6. Fabric and multicast: `NV_MEMORY_MULTICAST_FABRIC` and `NV_MEMORY_FABRIC` wrappers
   and the `mc_multicast_*` set, gated on the attributes. Logical endpoints last.

Each step adds its flag and a `requires` entry for the matrix (`tools/run_mc_tests.py`
uses `mc_feature_name()` values) so a GPU without the feature reports SKIP, not FAIL.
