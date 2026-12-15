---
functions: cuModuleLoad, cuModuleLoadData, cuModuleLoadDataEx, cuModuleLoadFatBinary, cuModuleUnload
family: module
status: measured
probe: module/load
sections: cuModuleLoad
hardware: any
---

# cuModuleLoad

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/module/cuModuleLoad.md`.

## libmc design

- **Tier.** `mc` only. The module API is libcuda-equivalent behaviour over
  `mcl` allocations; there is no bare driver call to expose.
- **Today.** `mc_module_load_data` (`mc/module/module.c:477`) parses the ELF
  (`elf_open`, `parse_functions`), then `upload_code` (`module.c:440`) makes
  one device allocation per module (`mc_malloc_device`, 64 KiB `PAGE_SIZE=BIG`),
  one host staging allocation, a copy, and frees the staging. The twin
  (`load.mc.c`) shows 10 driver calls per cubin load against libcuda's 0.
- **Arch check.** `mc_module_load_data` refuses a cubin built for another SM with
  `MC_EARCH`.
- **Proposed.** One code heap per context, sized at first use and grown by
  2 MiB HUGE blocks (the granularity libcuda uses for its globals). Each module
  sub-allocates its code and globals from it. The staging buffer becomes
  one per context, reused, so a load does no allocation in the common case.
- **Globals.** `unsupported_section` (`mc/module/cubin.c:285`) refuses `.nv.global`
  today. Globals need a data block per module and relocation of the
  references, which the design above provides.

## Beyond libcuda

- idea: **One allocation per context, not per module.** A module with a
  global costs libcuda a 2 MiB HUGE block (the probe). Sub-allocating from a
  shared heap lets a process with many small modules use one block. The
  driver accepts sub-allocations: `NV01_MEMORY_LOCAL_USER` takes a size and
  a `PAGE_SIZE` per call (`resource_list.h:538`).
- idea: **Right-sized pages.** A 4 KiB global does not need a 2 MiB page.
  The `NVOS32_ATTR_PAGE_SIZE` field lets a small data block use `BIG` pages.

## Differences

- gap `cuModuleLoadData/cubin/first`: libmc makes 10 driver calls for a cubin load (a 64 KiB device block, a host staging buffer, a copy, the free of the staging buffer); libcuda makes none on the first load (module/load).
- gap `cuModuleLoadData/cubin/second`: the same 10 calls in libmc; libcuda makes none on the second load of the same image (module/load).
- gap `cuModuleLoadData/globals`: libcuda allocates and maps a 2 MiB block for a module with a global (module/load). libmc refuses `.nv.global` with `MC_EUNSUPPORTED` (`mc/module/cubin.c:285`), and this build has no image with global data for the twin, so the section runs empty.
- gap `cuModuleUnload/cubin/first`: libmc's unload frees the module's code block; libcuda makes no driver call on this unload (module/load).
- gap `cuModuleUnload/globals`: libcuda frees its 2 MiB block (`UVM_FREE`, `RM_FREE`). libmc has no globals module to free: the section runs empty, as the load above does.
