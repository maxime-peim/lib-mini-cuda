---
functions: cuGraphAddKernelNode, cuGraphKernelNodeGetParams, cuGraphKernelNodeSetParams, cuGraphKernelNodeGetAttribute, cuGraphKernelNodeSetAttribute, cuGraphKernelNodeCopyAttributes, cuGraphNodeGetParams, cuGraphNodeSetParams, cuGraphExecKernelNodeSetParams, cuGraphExecMemsetNodeSetParams, cuGraphExecMemcpyNodeSetParams, cuGraphExecEventRecordNodeSetEvent, cuGraphExecEventWaitNodeSetEvent, cuGraphExecHostNodeSetParams, cuGraphExecBatchMemOpNodeSetParams, cuGraphExecChildGraphNodeSetParams, cuGraphExecNodeSetParams, cuGraphNodeSetEnabled, cuGraphNodeGetEnabled, cuGraphExecGetFlags, cuGraphExecGetId
family: graph
status: designed
probe: graph/kernel_exec
sections: 
hardware: any (batch memory-op nodes need CU_DEVICE_ATTRIBUTE_CAN_USE_STREAM_MEM_OPS)
---

# Kernel, memset, memcpy and event nodes; exec-side node updates

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/graph/graph_kernel_exec.md`.

## libmc design

Tier `mc`. No `mcl` call is needed.

- Node types map onto existing libmc primitives. Kernel nodes use
  `mc_launch_kernel` (`mc/module/module.c`) with the parameters recorded per node.
  Memset and memcpy nodes use `mc_memcpy_async` and a memset helper on the
  stream's CE channel. Event record and wait nodes use `mc_event_record` and
  `mc_stream_wait_event`.
- The executable keeps a prebuilt pushbuffer per stream channel (the channel
  already has a pushbuffer buffer: `mc/channel/channel.c`). Parameter updates
  rewrite the parameter slots in that pushbuffer and nothing else. This matches
  the measured update, which makes no driver call and costs little host time
  (`graph_instantiate`).
- Enable flags live in a per-executable byte array. Disabled nodes are skipped
  when the pushbuffer is built, so a toggle rewrites the pushbuffer rather than
  leaving a dead packet.
- `cuGraphExecUpdate` in libmc refuses topology changes the same way and
  returns the same result codes, so callers that check `CUgraphExecUpdateResult`
  behave the same.

## Beyond libcuda

- idea: Skip the launch-time host work for an unchanged executable.
  libcuda's launch cost grows with the node count with no driver call
  (`graph_instantiate` scale), which points at per-launch host work. A
  pushbuffer that is never rebuilt for an unchanged exec removes it.
  Evidence: the scale probe's launch and update timings; the driver allows
  it since launch is a GPFIFO submission (`CLAUDE.md`).
- idea: A kernel priority that is honoured per launch is a libmc feature
  only if the flag is wired; not yet evidence-backed.
