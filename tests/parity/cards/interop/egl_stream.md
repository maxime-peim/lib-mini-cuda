---
functions: cuEGLApiInit, cuEGLStreamConsumerConnect, cuEGLStreamConsumerConnectWithFlags, cuEGLStreamConsumerDisconnect, cuEGLStreamConsumerAcquireFrame, cuEGLStreamConsumerReleaseFrame, cuEGLStreamProducerConnect, cuEGLStreamProducerDisconnect, cuEGLStreamProducerPresentFrame, cuEGLStreamProducerReturnFrame
family: interop
status: designed
probe: none
sections:
hardware: an EGL display and an EGLStream (a producer and consumer pair). Gate: mc_feature_supported(MC_FEAT_EGL_INTEROP) (proposed)
---

# cuEGLApiInit and the EGLStream producer and consumer calls

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/egl_stream.md`.

## libmc design

- `mc` tier: `mc_egl_init` that checks for an EGL display before calling into libcuda's EGL path, returning an error instead of crashing. This is a case where libmc can do better: the crash is a libcuda limit, not a driver limit.
- Consumer and producer calls: a small state machine per connection (`mc_egl_stream_t`), with the acquire and release frame calls mapped to the graphics resource table of `graphics_resource`.

## Beyond libcuda

- idea: Guard the EGL init. The measured crash shows libcuda does not; libmc
  should not inherit it.
