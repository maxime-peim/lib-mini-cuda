/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 *
 * driver/rm_info.h — the device and OS query wrappers implemented by driver/rm_info.c:
 * the card table and system parameters, NUMA and OS events, the FB heap, memory
 * accounting, the class list and architecture id, the GPU id, object export and
 * import, and handle-duplicate checks.  Library-internal.
 */
#ifndef MC_DRIVER_RM_INFO_H
#define MC_DRIVER_RM_INFO_H

#include <nvtypes.h>

#include <nv-ioctl.h> /* nv_ioctl_card_info_t */
#include <nvlimits.h> /* NV_MAX_DEVICES */
#include <nvstatus.h>

/* The whole NV_ESC_CARD_INFO table (every slot, valid or not) on the control fd. */
NV_STATUS mc__rm_card_table(int ctl_fd, nv_ioctl_card_info_t ci[NV_MAX_DEVICES]);

/* NV_ESC_SYS_PARAMS on the control fd, with the memblock size the caller chooses. */
NV_STATUS mc__rm_sys_params(int ctl_fd, NvU64 memblock_size);

/* NV_ESC_NUMA_INFO on a device fd: the NUMA node the system assigned the card. */
void mc__rm_numa_info(int dev_fd);

/* NV_ESC_ALLOC_OS_EVENT on a device fd, which is also the event's fd. */
NV_STATUS mc__rm_alloc_os_event(int dev_fd, NvHandle client, NvHandle device);

/* NV0000_CTRL_CMD_OS_UNIX_EXPORT_OBJECTS_TO_FD: put `n` objects of `device` into the
 * slots of `fd` from `index`.  `max_objects` and `metadata` (64 bytes) describe the
 * fd on the first export to it, and are ignored after. */
NV_STATUS mc__rm_export_objects(int ctl_fd, NvHandle client, int fd, NvHandle device,
                                NvU16 max_objects, const NvU8 *metadata, const NvHandle *objects,
                                NvU16 n, NvU16 index);

/* NV0000_CTRL_CMD_OS_UNIX_GET_EXPORT_OBJECT_INFO: the slot count and the 64-byte
 * metadata an exporter gave `fd`. */
NV_STATUS mc__rm_export_object_info(int ctl_fd, NvHandle client, int fd, NvU16 *out_max_objects,
                                    NvU8 *out_metadata);

/* NV0000_CTRL_CMD_OS_UNIX_IMPORT_OBJECTS_FROM_FD: the `count` objects from slot
 * `index` of `fd`, as new handles under `parent`, in one call. */
NV_STATUS mc__rm_import_objects(int ctl_fd, NvHandle client, int fd, NvHandle parent, NvU16 index,
                                NvU16 count, NvHandle *out_handles);

/* NV0000_CTRL_CMD_CLIENT_OBJECTS_ARE_DUPLICATES: whether two memory handles of
 * `client` are the same object. */
NV_STATUS mc__rm_objects_are_duplicates(int ctl_fd, NvHandle client, NvHandle a, NvHandle b);

/* NV0000_CTRL_OS_UNIX_CMD_MEMACCT_GET_IMPL on the root client: which memory
 * accounting RM runs.  NV_ERR_NOT_SUPPORTED, with no ioctl, on a release without
 * the control. */
NV_STATUS mc__rm_memacct_impl(int ctl_fd, NvHandle client, NvU32 *out_impl);

/* NV2080_CTRL_CMD_FB_GET_INFO_V2 on a subdevice: the heap's free and total bytes,
 * asked with the indices libcuda's cuMemGetInfo asks for. */
NV_STATUS mc__rm_fb_heap(int ctl_fd, NvHandle client, NvHandle subdevice, NvU64 *out_free,
                         NvU64 *out_size);

/* NV2080_CTRL_CMD_MC_GET_ARCH_INFO on a subdevice.  `implementation` is only
 * meaningful together with `architecture`: the values are namespaced per architecture. */
NV_STATUS mc__rm_get_arch_info(int ctl_fd, NvHandle h_client, NvHandle h_subdevice,
                               NvU32 *out_architecture, NvU32 *out_implementation,
                               NvU32 *out_revision);

/* NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2 on a DEVICE: writes at most `max_classes`
 * entries and stores the count in *out_count. */
NV_STATUS mc__rm_get_classlist(int ctl_fd, NvHandle h_client, NvHandle h_device, NvU32 *out_classes,
                               NvU32 max_classes, NvU32 *out_count);

/* NV2080_CTRL_CMD_GPU_GET_ID on a subdevice: RM's id for the GPU, which
 * NV_ESC_ATTACH_GPUS_TO_FD takes. */
NV_STATUS mc__rm_gpu_id(int ctl_fd, NvHandle client, NvHandle subdevice, NvU32 *out_gpu_id);

/* NV_ESC_ATTACH_GPUS_TO_FD on `fd`, a control fd of its own: the GPU whose objects
 * it will carry. */
NV_STATUS mc__rm_attach_gpu_to_fd(int fd, NvU32 gpu_id);

#endif /* MC_DRIVER_RM_INFO_H */
