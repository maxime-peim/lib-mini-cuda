# copy: copies, memsets, arrays, textures, surfaces, tensor maps

libcuda's side of this family (what libcuda does, measured) is libcuda-research's `cards/copy/README.md`.

## Proposed libmc architecture

Two tiers, as the other families use them.

- **mcl** (`mc/driver/`, `mc/include/mc/mcl.h`) wraps the driver calls.
  Arrays need `mcl_rm_alloc` with the block-linear attributes and
  `mcl_uvm_map_external`. Nothing else is new.
- **mc** (`mc/stream/`, `mc/hal/`) holds the copy engine.
  - `mc_memcpy` and `mc_memcpy_async` (`mc/stream/memcpy.c`) already run the
    1D copy class method stream (`mc__write_transfer_methods`,
    `mc/hal/methods.c:99`). They need the pitch and 2D forms added.
  - Memset: the copy class has a constant remap. `SET_REMAP_CONST_A`
    (`clc8b5.h:123`), `SET_REMAP_COMPONENTS` (`clc8b5.h:125`) and
    `LAUNCH_DMA_REMAP_ENABLE` (`clc8b5.h:68`) make the engine write a constant
    instead of reading a source. libmc would add `mc__write_remap_methods`
    beside the transfer writer.
  - Arrays and textures: a new `mc/memory/array.c`, with a block-linear
    allocator and two pools: texture headers and samplers.
  - Peer copies: `SET_DST_PHYS_MODE_TARGET_PEERMEM` (`clc8b5.h:46`) names a
    peer target. libmc would use it for direct peer copies once peer access is
    enabled, with a staged fallback.

libmc has no array, texture, memset, 2D or 3D, peer, batch or tensor-map
calls today. The twin exists only for the linear copies.

## Ordered implementation plan

1. Keep the linear copies on the copy class. The twin already matches libcuda
   on every section.
2. Memset through the copy class remap. This is the cheapest new method
   family, and it covers all twelve memset functions.
3. Pitched 2D and 3D copies. First resolve the 2D method set (below).
4. Batch and attribute copies, as sequences of single copies on one stream.
   Measure first whether libcuda submits a batch once.
5. Peer copies, behind a peer-access check and a staged fallback.
6. Arrays: the block-linear allocator, the copy-into-array paths, descriptors,
   then mipmapped arrays.
7. Texture and surface objects: the header and sampler pools, then the legacy
   references as thin wrappers over objects.
8. Tensor-map encoding. Port the host-side encoder, but the A2 refuses it
   (NOT_SUPPORTED), so it can be verified only on sm_90 hardware. Until then,
   test the argument checks, which run before the refusal.
