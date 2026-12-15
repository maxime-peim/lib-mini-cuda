---
functions: cuGLInit, cuGLCtxCreate, cuGLGetDevices, cuGLRegisterBufferObject, cuGLUnregisterBufferObject, cuGLSetBufferObjectMapFlags, cuGLMapBufferObject, cuGLMapBufferObjectAsync, cuGLUnmapBufferObject, cuGLUnmapBufferObjectAsync
family: interop
status: measured
probe: interop/refusals
sections: cuGL
hardware: an OpenGL context on a display (or headless EGL). The A2 host has no GL context. Gate: mc_feature_supported(MC_FEAT_GL_INTEROP) (proposed)
---

# cuGLInit, cuGLCtxCreate, cuGLGetDevices and the legacy GL buffer calls

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/gl.md`.

## libmc design

- `mc` tier: `mc_gl_init` and `mc_gl_get_devices`, which call into the GL library only when asked. Keep libmc free of a GL dependency: the `mc` library builds without GL, and the GL functions live in a separate `mc_interop_gl` unit that loads the GL library at run time. This avoids a link-time GL requirement on headless hosts.
- The legacy buffer calls: implement them as thin wrappers over the graphics resource path (see `graphics_resource`), not as a second implementation.

## Beyond libcuda

- idea: Sharing the resource path with `graphics_resource` removes
  duplication; that is a structural gain, not a measured one. None verified.
