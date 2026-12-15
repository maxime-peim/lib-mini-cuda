---
functions: cuGraphicsGLRegisterBuffer, cuGraphicsGLRegisterImage, cuGraphicsEGLRegisterImage, cuGraphicsUnregisterResource, cuGraphicsMapResources, cuGraphicsUnmapResources, cuGraphicsResourceSetMapFlags, cuGraphicsResourceGetMappedPointer, cuGraphicsResourceGetMappedMipmappedArray, cuGraphicsSubResourceGetMappedArray, cuGraphicsResourceGetMappedEglFrame
family: interop
status: measured
probe: interop/refusals
sections: cuGraphics
hardware: a GL or EGL object on a display (GL buffer, GL image, EGL image). The A2 host has no such object. Gate: mc_feature_supported(MC_FEAT_GL_INTEROP) or MC_FEAT_EGL_INTEROP (proposed)
---

# cuGraphicsGLRegisterBuffer and the graphics resource API

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/graphics_resource.md`.

## libmc design

- `mc` tier: one resource table, `mc_graphics_resource_t`, shared by the GL, EGL and VDPAU registration paths (see `vdpau` card). Map and unmap are stream-ordered, like the copies.
- Keep the GL and EGL dependencies out of the core library: register functions take an already-created object handle, and the caller owns the GL or EGL context.
- Validation: return `MC_EINVAL` for a zero object before any call, as libcuda does (`INVALID_VALUE`), and map the NULL EGL image to the same status instead of libcuda's `UNKNOWN`.

## Beyond libcuda

- idea: Return the specific status for a NULL EGL image (`INVALID_VALUE`)
  rather than libcuda's `UNKNOWN`. Measured with the probe.
