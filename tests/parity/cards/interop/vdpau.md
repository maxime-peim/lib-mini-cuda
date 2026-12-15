---
functions: cuVDPAUGetDevice, cuVDPAUCtxCreate, cuGraphicsVDPAURegisterVideoSurface, cuGraphicsVDPAURegisterOutputSurface
family: interop
status: designed
probe: none
sections:
hardware: an X display with a VDPAU driver (libvdpau and a VdpDevice). Gate: mc_feature_supported(MC_FEAT_VDPAU_INTEROP) (proposed)
---

# cuVDPAUGetDevice, cuVDPAUCtxCreate, cuGraphicsVDPAURegisterVideoSurface, cuGraphicsVDPAURegisterOutputSurface

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/interop/vdpau.md`.

## libmc design

- `mc` tier: `mc_vdpau_get_device` and `mc_vdpau_ctx_create`, plus registration into the `graphics_resource` table. Do not link libvdpau in the core library; load it at run time from the caller's display.
- Low priority: VDPAU is legacy, and the same surfaces are reachable through the EGL or GL resource paths on supported systems.

## Beyond libcuda

None: nothing measured or designable without a display.
