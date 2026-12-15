---
functions: cuFuncGetAttribute, cuFuncSetAttribute, cuFuncSetCacheConfig, cuFuncSetSharedMemConfig, cuFuncSetSharedSize
family: module
status: measured
probe: module/load
sections: cuFuncGetAttribute
hardware: any
---

# cuFuncGetAttribute

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuFuncGetAttribute.md`.

## libmc design

- **Tier.** `mc`. `mc_function_t` already carries `registers`, `barriers`,
  `static_shared` and `local_bytes` (`module.c`, `function_attr`).
- **Gap.** No public attribute query, and no setters. Add
  `mc_function_get_attribute` reading the same fields, and store setter values
  in `mc_function_t`, applied in `mc__smem_config` (`hal/launch.c`).
- **Refusal.** `describe_block` (`module.c:603`) refuses `local_bytes != 0`;
  the attribute query must still report it, so a caller can size its local
  memory.

## Beyond libcuda

None: the attribute reads are already free.
