---
functions: cuStreamBeginCapture, cuStreamBeginCaptureToGraph, cuStreamBeginRecaptureToGraph, cuStreamBeginCaptureToCig, cuStreamEndCapture, cuStreamEndCaptureToCig, cuStreamIsCapturing, cuStreamGetCaptureInfo, cuStreamUpdateCaptureDependencies
family: stream
waits: graph
status: designed
probe: stream/capture
sections: cuStreamIsCapturing/
hardware: any (CIG needs Windows and D3D12)
---

# cuStreamCapture

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuStreamCapture.md`.

## libmc design

libmc has no capture. The `mcl` tier needs none. The `mc` tier can build capture on the graph family once that exists.
Until then the functions are missing: libmc exports none of them, and this card waits on the graph family
(`waits: graph` above). No function here returns a status.

## Beyond libcuda

None until graphs exist.
