---
functions: cuTexObjectGetResourceDesc, cuTexObjectGetTextureDesc, cuTexObjectGetResourceViewDesc
family: copy
status: designed
probe: copy/texture
sections: cuTexObjectGet
hardware: any
---

# cuTexObjectGet

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuTexObjectGet.md`.

## libmc design

Keep the three descriptors with the pool slot's host-side record. Return them without a call.

## Beyond libcuda

None.
