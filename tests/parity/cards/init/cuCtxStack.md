---
functions: cuCtxSetCurrent, cuCtxGetCurrent, cuCtxPushCurrent, cuCtxPopCurrent, cuCtxGetDevice
family: init
status: parity
probe: init/ctx_create
also: init/ctx_stack, init/primary_reset
sections: cuCtxSetCurrent/, cuCtxGetCurrent/, cuCtxPushCurrent/, cuCtxPopCurrent/, cuCtxGetDevice/, cuCtxDestroy/destroy_
hardware: any
---

# cuCtxSetCurrent

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuCtxStack.md`.

## libmc design

`mc_ctx_get_current`, `mc_ctx_set_current`, `mc_ctx_push_current` and `mc_ctx_pop_current`
(`mc/context/current.c`) keep a thread-local stack of context pointers, as libcuda's
(research `init/ctx_stack`): set on an empty stack pushes, on a non-empty one replaces the
top, and NULL pops (a no-op when empty); pop on an empty stack is `MC_ECONTEXT` and leaves
the output alone, and a NULL output still pops; a NULL push and a NULL output to get are
`MC_EINVAL`. Each call checks the process state first (`MC_PROCESS_GUARD`): before
`mc_driver_init` it is `MC_ENOT_INITIALIZED`, after exit `MC_EDEINITIALIZED`. No driver call,
as libcuda's. Not exposed through `mcl`: `mcl` is the bare driver call and takes handles
explicitly.

`mc_init_ex`, libmc's `cuCtxCreate`, pushes the context it builds, and `mc_fini` pops it when
it tops the calling thread's stack; under the top the entry stays and a later pop returns the
destroyed handle, as libcuda's (`destroy_top`, `destroy_under`). A primary context is current
only once pushed or set, as `cuDevicePrimaryCtxRetain` leaves the stack alone. The stack only
names contexts: libmc's other calls take theirs as an argument, and a NULL argument is
libcuda's "no current context".

From a host function or callback `mc_ctx_get_current` is `MC_ENOT_PERMITTED`, as libcuda's
(`stream/host_func_call`). Unmeasured, chosen here: set, push and pop from a host function act
on the worker thread's own stack (code comment in `mc/context/current.c`); libcuda's answer
there is not measured.

## Beyond libcuda

None.

## Differences

- gap `cuCtxGetDevice/after-reset`: `cuCtxGetDevice` has no libmc function; its sections run empty and print
  nothing.
