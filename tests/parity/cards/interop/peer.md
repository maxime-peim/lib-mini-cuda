---
functions: cuDeviceCanAccessPeer, cuDeviceGetP2PAttribute, cuCtxEnablePeerAccess, cuCtxDisablePeerAccess
family: interop
status: measured
probe: interop/peer
sections:
hardware: two GPUs (any PCIe pair); NVLink changes the attribute values, not the calls. Gate: mc_feature_supported(MC_FEAT_PEER_ACCESS) (proposed)
---

# cuDeviceCanAccessPeer, cuDeviceGetP2PAttribute, cuCtxEnablePeerAccess, cuCtxDisablePeerAccess

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/peer.md`.

## libmc design

- `mcl` tier: `mcl_uvm_map_external` (`mc/include/mc/mcl.h`, already present) covers the mapping step. Add thin wrappers for `UVM_ENABLE_PEER_ACCESS` and `UVM_DISABLE_PEER_ACCESS` and for `NV50_P2P` allocation in `mc/driver/`.
- `mc` tier: `mc_peer_enable(ctx, peer)` and `mc_peer_disable(ctx, peer)`. Keep a per-pair bit in the context, so a repeat returns success without a driver call, and so disable reports `NOT_ENABLED` as libcuda does.
- Query: answer `mc_peer_can_access` and `mc_peer_attribute` from a table filled at `mc_init`, as libcuda does. The table must come from `NV2080_CTRL_CMD_GET_P2P_CAPS` (proposed: add the control to `mc/driver/`).

## Beyond libcuda

- idea: Expose the attributes libcuda hides behind `cuDeviceGetP2PAttribute`
  only as a single number. A caller that needs the performance rank for a
  specific path can read the RM table directly. Not verified on hardware.
  None else measured.
