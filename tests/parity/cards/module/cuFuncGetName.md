---
functions: cuFuncGetModule, cuFuncGetName, cuFuncGetParamCount, cuFuncGetParamInfo, cuFuncIsLoaded, cuFuncLoad
family: module
status: measured
probe: module/func
sections: cuFunc
hardware: any
---

# cuFuncGetName

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuFuncGetName.md`.

## libmc design

- **Tier.** `mc`. The data is in `mc_function_t`: `name`, `module`, `params[]`
  with `offset` and `size`, and `param_base`. `mc_module_get_function` already
  returns the record.
- **Gap.** Expose `mc_function_get_name`, `mc_function_param_count`,
  `mc_function_param_info`. `cuFuncGetModule` is `f->module`.
- **Loading state.** libmc has no lazy function loading; a function is usable
  once its module is. `cuFuncIsLoaded` returns LOADED for every function, and
  `cuFuncLoad` is a no-op. That matches libcuda in LAZY mode in these captures.

## Beyond libcuda

None.
