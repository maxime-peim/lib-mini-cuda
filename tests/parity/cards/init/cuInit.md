---
functions: cuInit
family: init
status: designed
probe: init/device_query
sections: cuInit/
hardware: any
---

# cuInit

libcuda's side of this card (contract, measurements, what libcuda does) is libcuda-research's `cards/init/cuInit.md`.

## libmc design

Decided (2026-12-09):

- An explicit process-wide `mc_driver_init()`, libmc's cuInit. It runs the
  process-wide steps 1 to 8 above, attaches every probed GPU, and keeps one
  shared root client and one UVM fd for the process.
- Each step is load-bearing or mimicry (decided 2026-12-13). A step that makes
  an object, changes RM's state, or answers something libmc uses fails
  `mc_driver_init`; a query made only because libcuda makes it, its answer
  dropped, warns when refused and init goes on (`mimic` in `mc/gpu/init.c`).
  On the A2 no query is refused, so the calls are the same either way.
- A device table with an entry for every GPU, in libcuda's ordinal order (the
  ordinal rule above, honoring `CUDA_VISIBLE_DEVICES` and `CUDA_DEVICE_ORDER`).
  Its shape, with the source of each field:

```c
typedef struct mc_dev_info {
    uint32_t ordinal;        /* CUDA ordinal: rule above, not the minor          */
    uint32_t dev_inst;       /* /dev/nvidia<N>, GPU_GET_ID_INFO_V2 deviceInstance */
    uint32_t gpu_id;         /* GPU_GET_PROBED_IDS entry, e.g. 0x5e00            */
    uint16_t pci_domain, pci_bus, pci_slot, pci_func;   /* CARD_INFO / BUS_GET_INFO_V2 */
    uint32_t pci_device_id, pci_subsys_id, pci_rev;     /* BUS_GET_PCI_INFO            */
    uint8_t  uuid[16];       /* GPU_GET_GID_INFO, FORMAT_BINARY                   */
    char     name[64];       /* GPU_GET_NAME_STRING, once                          */
    uint64_t fb_heap_bytes;  /* FB_GET_INFO_V2 HEAP_SIZE << 10                     */
    uint32_t arch, impl, rev;               /* MC_GET_ARCH_INFO (0x170, 0x07, 0xa1)  */
    uint32_t sm_version;                    /* GR_GET_INFO SM_VERSION (0x806)        */
    uint32_t sm_per_tpc;                    /* GR_GET_INFO LITTER_NUM_SM_PER_TPC (2) */
    uint32_t gpc_mask, tpc_mask[MC_MAX_GPC];/* GR_GET_GPC_MASK / GR_GET_TPC_MASK    */
    uint32_t sm_count;                      /* popcount(tpc_mask) * sm_per_tpc (10)  */
    uint32_t pcie_atomics_host, pcie_atomics_peer;  /* BUS_GET_PCIE_SUPPORTED_GPU_ATOMICS, mapping open */
    int      attr[CU_DEVICE_ATTRIBUTE_MAX]; /* filled as each source is decoded; see cuDeviceAttribute */
} mc_dev_info_t;
```

- `mc_init` stays as a wrapper that retains device 0's primary context
  (`cuDevicePrimaryCtx.md`). `mc_init_ex` binds by minor today
  (`mc/context/context.c:95-109`); that changes to the ordinal.
- The compute-channel model is libcuda's (`cuCtxCreate.md`): one graphics
  TSG of eight channels and two copy TSGs of four.

Built (2026-12-09): `mc_driver_init` creates the usermode window and both
FERMI VA spaces at init, as libcuda does. Every context borrows the client,
the control and UVM fds, the device, subdevice, BAR0 usermode window,
external VA space and P2P object of its ordinal's GPU
(`mc/gpu/init.h`, `mc__gpu_acquire`), and frees none of them.
- The `CUDA_VISIBLE_DEVICES` rules are in `mc__device_ordinals`
  (`mc/gpu/device_table.c`), checked by `tests/unit/mc_device_table_test.c`
  against libcuda's cases and the box's real UUIDs. Both failures return
  `MC_EINVAL` from `mc_driver_init`.
- The usermode window: libcuda maps `TURING_USERMODE_A` at `cuInit`. The libmc twin
  allocates `AMPERE_USERMODE_A` inside its own context. Both are accepted on the
  A2 (driver not recorded); which one a backend uses is a choice, not a driver rule.
- The process client needs its two `CLIENT_SET_INHERITED_SHARE_POLICY` calls,
  which libcuda sends (raw bytes in its capture: target the client handle, type
  `RS_SHARE_TYPE_PID`, `DUP_OBJECT` with no action, then `DEBUG` with
  `RS_SHARE_ACTION_FLAG_COMPOSE`). Measured on libmc (2026-12-09; board and
  driver not recorded): with zeroed policies, `UVM_REGISTER_GPU_VASPACE` on this client
  fails with `NV_ERR_INSUFFICIENT_PERMISSIONS`, since UVM dups the VA space out of it.

## Beyond libcuda

- idea: Cache the device name and total memory in the table. libcuda
  re-queries the name on every call (`cuDeviceProperties.md`). Nothing else
  here is decided as an improvement; attaching every GPU is the libcuda
  behaviour and the table needs it.

## Differences

- gap `cuInit/first`: libmc maps `RM_USER_SHARED_DATA` read-write over
  the release's `NV00DE_SHARED_DATA` (its `0xc70` bytes on 615.71.09, the
  length libcuda's `RM_MAP_MEMORY` asks for) and the usermode windows
  read-write; libcuda maps 4 KiB read-only and the windows write-only. Every libmc RM mapping goes through
  one read-write helper in `mc/driver/rm.c`.
- gap `cuInit/first`: three anonymous reservations libcuda makes (96 MiB and two
  of 18.1 MiB) are not attributed to a purpose, so libmc does not make them. The
  fourth, 8 GiB at `0x200000000` on two GPUs (4 GiB per visible GPU plus 2 MiB),
  is libmc's VA pool, made by `mc_driver_init` (`MC_VA_POOL_BYTES`); libcuda takes
  its stream aliases from it (libcuda-research `cards/stream/cuStreamWriteValue.md`).
- intended `cuInit/first`: libmc does not issue `0x20810108` (on an
  `NV2081_BINAPI` it does not allocate), `0x20808159` or `0x20808162`, which
  the open headers do not define (raw ids above).
- intended `cuInit/first`: libmc makes one strict `CHECK_VERSION_STR`, its
  `MC_EVERSION` guard, before its first `SYS_PARAMS`: every other ioctl's
  layout is the release's. libcuda makes none in this capture. The kernel does not gate other ioctls on it
  (`kernel-open/nvidia/nv.c:2846`).
- quirk `cuInit/first`: libcuda frees `h4` (and `h12` for the second GPU)
  with `NV_OK` before any allocation of that handle appears in the trace, then
  allocates `NV01_DEVICE_0` with the same handle (measured, `cuInit/first`).
  Whether this is a failed allocation that consumed the handle is open.
- quirk `cuInit/first`: `BUS_GET_PCIE_SUPPORTED_GPU_ATOMICS` on `0x5e00`
  returns `NV_ERR_NOT_SUPPORTED` at the tail and `NV_OK` in the GPU block.
