---
functions: cuThreadExchangeStreamCaptureMode
family: stream
waits: graph
status: designed
probe: stream/capture
sections: cuThread
hardware: any
---

# cuThreadExchangeStreamCaptureMode

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/stream/cuThreadExchangeStreamCaptureMode.md`.

## libmc design

libmc has no capture. Thread-local mode is host state; no driver call.

## Beyond libcuda

None.
