---
functions: cuMemcpy3DPeer, cuMemcpy3DPeerAsync
family: copy
status: designed
probe: copy/memcpy_peer
sections: cuMemcpy3DPeer
hardware: two GPUs with peer access (`MC_FEAT_PEER_COPY`, proposed)
---

# cuMemcpy3DPeer

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpy3DPeer.md`.

## libmc design

libmc has no peer copy: `mc_memcpy` resolves both buffers in one context's allocation table and rejects a pair from two contexts (`resolve_copy`). A peer copy needs the two contexts' allocation tables and one copy-engine channel on the source device, with the destination addressed through `PEERMEM`. Enable peer access in `mc_init` behind `MC_FEAT_PEER_COPY`.

The 3D form is the pitched form of the same copy, so it follows the 2D work in `cuMemcpy2D`.

## Beyond libcuda

- idea: As for `cuMemcpyPeer`. The 3D form adds nothing a libmc 2D loop
  would not give.
