---
functions: cuGraphCreate, cuGraphDestroy, cuGraphDestroyNode, cuGraphClone, cuGraphNodeFindInClone, cuGraphGetId, cuGraphGetNodes, cuGraphGetRootNodes, cuGraphGetEdges, cuGraphNodeGetType, cuGraphNodeGetDependencies, cuGraphNodeGetDependentNodes, cuGraphNodeGetContainingGraph, cuGraphNodeGetLocalId, cuGraphNodeGetToolsId, cuGraphAddDependencies, cuGraphRemoveDependencies, cuGraphDebugDotPrint, cuGraphAddEmptyNode, cuGraphAddHostNode, cuGraphHostNodeGetParams, cuGraphHostNodeSetParams, cuGraphAddMemsetNode, cuGraphMemsetNodeGetParams, cuGraphMemsetNodeSetParams, cuGraphAddMemcpyNode, cuGraphMemcpyNodeGetParams, cuGraphMemcpyNodeSetParams, cuGraphAddEventRecordNode, cuGraphEventRecordNodeGetEvent, cuGraphEventRecordNodeSetEvent, cuGraphAddEventWaitNode, cuGraphEventWaitNodeGetEvent, cuGraphEventWaitNodeSetEvent, cuGraphAddChildGraphNode, cuGraphChildGraphNodeGetGraph, cuGraphAddBatchMemOpNode, cuGraphBatchMemOpNodeGetParams, cuGraphBatchMemOpNodeSetParams, cuUserObjectCreate, cuUserObjectRetain, cuUserObjectRelease, cuGraphRetainUserObject, cuGraphReleaseUserObject
family: graph
status: designed
probe: graph/build
sections: 
hardware: any
---

# Graph construction, queries and user objects

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/graph/graph_build.md`.

## libmc design

Tier `mc`, the libcuda-equivalent behaviour. There is no `mcl` call to add: the
family is bookkeeping.

- `mc_graph_t` in `mc/context/context.h`: a node array with a per-node
  parameter block, an edge list, and a cached topological order. Build it on
  the existing `mc_stream_t` and `mc_event_t` types, which name channels, so a
  record or wait node stores a pointer to an `mc_event_t`, as libcuda does.
- Node params are copied by value, mirroring the `Get`/`Set` behaviour that
  the trace shows. Keep `CUDA_MEMSET_NODE_PARAMS`-equivalent structs with the
  libmc memset and memcpy signatures (`mc_memcpy`, `mc_memcpy_async`).
- User objects: `mc_user_object_t` with an atomic refcount and a destructor
  called on the last release, owned by the graph through `mc_graph_retain_object`.
- `mc_graph_clone` copies the node array and remaps edges by index. No driver
  call is needed, so none is made.
- Batch memory-op nodes wait for a feature gate (see below); until then libmc
  returns `MC_EUNSUPPORTED` from the add call instead of accepting it, which
  differs from libcuda on this A2 and is a deliberate, documented difference.

## Beyond libcuda

- idea: Validate the batch memory-op attribute at add time. libcuda accepts
  the node on a device that reports the capability as 0, with no driver
  call. libmc can refuse it there, and report the gate by name. The driver's
  own behaviour at launch is not measured (see Open questions).
- idea: `cuGraphChildGraphNodeGetGraph` returns a new handle. libmc can
  return the stored child pointer, which makes the round-trip an identity.
  No driver evidence is needed: the handle is host state.
