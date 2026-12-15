---
functions: cuTexRefGetAddress, cuTexRefGetAddressMode, cuTexRefGetArray, cuTexRefGetBorderColor, cuTexRefGetFilterMode, cuTexRefGetFlags, cuTexRefGetFormat, cuTexRefGetMaxAnisotropy, cuTexRefGetMipmapFilterMode, cuTexRefGetMipmapLevelBias, cuTexRefGetMipmapLevelClamp, cuTexRefGetMipmappedArray
family: copy
status: designed
probe: copy/texture
sections: cuTexRefGet
hardware: any
---

# cuTexRefGet

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuTexRefGet.md`.

## libmc design

Implement the references as thin records over the object API: a reference holds an array, a mipmapped array or an address, and its format, filter, address and border state. Binding a reference creates an internal texture object, once, when the reference is used.

## Beyond libcuda

None.
