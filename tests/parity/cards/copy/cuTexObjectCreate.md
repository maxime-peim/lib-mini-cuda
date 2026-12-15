---
functions: cuTexObjectCreate
family: copy
status: designed
probe: copy/texture
sections: cuTexObjectCreate
hardware: any
---

# cuTexObjectCreate

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/copy/cuTexObjectCreate.md`.

## libmc design

The object is a descriptor the hardware reads from memory. libmc would write it into a header pool, mapped once at context creation, and give back its index as the handle. The pool and its sizes are the open question here; the sampler descriptor takes a second pool with the same scheme.

## Beyond libcuda

- idea: A texture object is a few words. Pool slots make create and destroy
  O(1) with no call, which libcuda also has. A libmc that keeps the pool
  host-visible can read descriptors back without a copy.
