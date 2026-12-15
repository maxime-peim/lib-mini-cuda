---
functions: cuGraphInstantiate, cuGraphInstantiateWithFlags, cuGraphInstantiateWithParams, cuGraphUpload, cuGraphLaunch, cuGraphExecUpdate, cuGraphExecDestroy
family: graph
status: designed
probe: graph/scale
sections: cuGraph
hardware: any
---

# Instantiate, upload, launch, update and executable destruction

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/graph/graph_instantiate.md`.

## libmc design

Tier `mc`, built on `mcl` calls that exist: `mcl_rm_alloc`, `mcl_rm_control`,
`mcl_uvm_map_external` (`mc/include/mc/mcl.h`).

- An executable pool of 2 MiB vidmem blocks, built on `mcl_rm_alloc` and
  `mcl_uvm_map_external` with the huge-page attribute, sub-allocated per
  executable. Keep freed blocks on a free list; release them at `mc_fini`, as
  libcuda does at context teardown.
- Instantiate writes the pushbuffer and parameter slots for every node into the
  executable's blocks. What `cuGraphUpload` must do beyond that is not measured:
  libcuda's upload costs host time (about 1.7 us per node) and no driver call,
  so libmc starts with an upload that waits on the stream and copies nothing.
- Launch: one GPFIFO entry per launch that points at the prebuilt pushbuffer, then
  USERD GPPut and the doorbell, in the order `CLAUDE.md` gives. No per-node host
  work.
- Update: rewrite the parameter slots in the prebuilt pushbuffer and nothing
  else. The measured update already avoids a re-instantiate by 80 times, so this
  is the path to keep.

## Beyond libcuda

- idea: Release executable memory at `cuGraphExecDestroy` when it is idle,
  to a budget, instead of holding it to context teardown. libcuda's pool
  keeps 90 MiB for a 1024-node graph after the graph is gone. The driver
  permits the release (`RM_FREE`, `UVM_UNMAP_EXTERNAL`); the policy is
  libcuda's choice.
- idea: Make launch cost independent of node count by prebuilding the
  pushbuffer at instantiate, if the measurement in Open questions shows
  per-launch host work.
