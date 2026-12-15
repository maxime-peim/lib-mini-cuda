---
functions: cuGraphAddMemAllocNode, cuGraphMemAllocNodeGetParams, cuGraphAddMemFreeNode, cuGraphMemFreeNodeGetParams, cuDeviceGetGraphMemAttribute, cuDeviceSetGraphMemAttribute, cuDeviceGraphMemTrim, cuGraphConditionalHandleCreate, cuGraphAddNode, cuGraphAddExternalSemaphoresSignalNode, cuGraphAddExternalSemaphoresWaitNode, cuGraphExternalSemaphoresSignalNodeGetParams, cuGraphExternalSemaphoresSignalNodeSetParams, cuGraphExternalSemaphoresWaitNodeGetParams, cuGraphExternalSemaphoresWaitNodeSetParams, cuGraphExecExternalSemaphoresSignalNodeSetParams, cuGraphExecExternalSemaphoresWaitNodeSetParams
family: graph
status: designed
probe: graph/mem_cond
sections: 
hardware: any for graph memory and conditional nodes on A2; external semaphores need an imported semaphore (MC_FEAT_EXT_SEMAPHORE, proposed)
---

# Graph memory, conditional nodes and external semaphore nodes

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/graph/graph_mem_cond.md`.

## libmc design

Tier `mc`, on `mcl` calls.

- Graph-memory alloc node: reserve the address with `mmap(PROT_NONE)` as
  `cards/memory/cuMemAlloc.md` describes, then back it at first launch with the
  same RM alloc and UVM map that `mc_malloc_device` uses. Size the backing to the
  request, not to 32 MiB: the BIG page size (`NVOS32_ATTR_PAGE_SIZE`) allows a
  64 KiB backing. Evidence and driver allowance: `cards/memory/cuMemAlloc.md`,
  "Page size by request".
- Trim: `mc_graph_mem_trim` releases idle backing with `mcl_uvm_unmap_external` and
  `mcl_rm_free`, and keeps the reservation.
- Conditional node: a device-visible condition word from `mc_malloc_device`, a body
  graph as a child `mc_graph_t`, and the default assignment written at launch
  through the channel's semaphore path. The device-side set is not measured yet,
  so the launch path for it is not specified (Open questions).
  `MC_FEAT_GRAPH_CONDITIONAL` gates the node until the device-side set is measured.
- External semaphore node: a wrapper that stores the semaphore pointers and
  forwards them to a wait or signal pushbuffer packet. Import is not in libmc;
  `MC_FEAT_EXT_SEMAPHORE` gates the node until import exists.

## Beyond libcuda

- idea: Backing sized to the request, as above: the trace shows 32 MiB for
  64 KiB, so libmc can allocate 64 KiB and leave the counters honest. None
  beyond the backing size: the conditional and external semaphore paths have
  no measured cost to improve.
