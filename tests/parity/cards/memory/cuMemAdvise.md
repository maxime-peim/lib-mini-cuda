---
functions: cuMemAdvise
family: memory
status: parity
probe: memory/mem_advise
sections: cuMemAdvise/
also: memory/mem_claims_managed, memory/mem_states, memory/mem_managed
hardware: any
---

# cuMemAdvise

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/memory/cuMemAdvise.md`.

## libmc design

`mc_mem_advise(ctx, ptr, n, advice, location)` in `mc/memory/advise.c`, with `mc_mem_advise_t`, `mc_mem_location_type_t` and `mc_mem_location_t` numbered and laid out as CUDA's. It applies the table above, makes the one UVM call through `mc__uvm_enable_read_duplication`, `mc__uvm_set_preferred_location` and `mc__uvm_set_accessed_by` (and the existing unset wrappers), and records the advice in one byte per page of the managed block, which the range queries read and `mc__block_free` clears with the reset. The twin `mem_advise.mc.c` matches libcuda in all 61 sections, and its output matches libcuda's once `MC_EINVAL` (4) is read as `CUDA_ERROR_INVALID_VALUE` (1).

## Beyond libcuda

None: libmc keeps the advice per page, so it could skip a repeat whose state
is unchanged. It does not: the repeat is a call in libcuda, and UVM's own
state is the authority if anything else advises the range.

## Differences

- quirk: advice on a host NUMA location is a no-op for read-mostly and the
  preferred location, and refused for accessed-by; why is not known.
- quirk: device 7 is ignored by read-mostly and by unsetting the preferred
  location, and refused by every other advice.
- quirk: a pointer libcuda does not know is passed to UVM, which refuses it
  with `NV_ERR_INVALID_ADDRESS`.
