---
functions: cuOccupancyMaxActiveBlocksPerMultiprocessor, cuOccupancyMaxActiveBlocksPerMultiprocessorWithFlags, cuOccupancyMaxPotentialBlockSize, cuOccupancyMaxPotentialBlockSizeWithFlags, cuOccupancyAvailableDynamicSMemPerBlock
family: module
status: measured
probe: module/occupancy
sections: cuOccupancyMaxActiveBlocks
hardware: any
---

# cuOccupancyMaxActiveBlocksPerMultiprocessor

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuOccupancyMaxActiveBlocksPerMultiprocessor.md`.

## libmc design

- **Tier.** `mc`. Pure computation over `mc_arch_sm` (the per-SM limits in
  `mc/hal/arch.h`) and `mc_function_t`'s register and shared fields. No driver
  call, the same as libcuda.
- **Gap.** Not implemented. Write `mc_occupancy_max_active_blocks` over
  `struct mc_arch_sm`, with the carve-out choice in `mc__smem_config`
  (`hal/launch.c`).

## Beyond libcuda

None: libcuda's answer is already free. A test can check libmc against the
probe's numbers (6, 5, 20/768, 24576) on the A2.
