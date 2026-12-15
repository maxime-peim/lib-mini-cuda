---
functions: cuMemcpyPeer, cuMemcpyPeerAsync
family: copy
status: designed
probe: copy/memcpy_peer
sections: cuMemcpyPeer
hardware: two GPUs with peer access (`MC_FEAT_PEER_COPY`, proposed)
---

# cuMemcpyPeer

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuMemcpyPeer.md`.

## libmc design

libmc has no peer copy: `mc_memcpy` resolves both buffers in one context's allocation table and rejects a pair from two contexts (`resolve_copy`). A peer copy needs the two contexts' allocation tables and one copy-engine channel on the source device, with the destination addressed through `PEERMEM`. Enable peer access in `mc_init` behind `MC_FEAT_PEER_COPY`.

## Beyond libcuda

- idea: A direct `PEERMEM` copy skips the staged route if libcuda has one;
  the probe cannot show that. Measure the bandwidth of both states untraced
  before claiming a gain.
