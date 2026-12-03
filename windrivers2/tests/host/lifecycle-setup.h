/* SPDX-License-Identifier: MIT */
/* Included by the host-only lifecycle miniport after the adapter definition. */
static NTSTATUS lifecycle_setup_objects(osvgpu_wddm_adapter *adapter);
static NTSTATUS lifecycle_setup_system_memory(osvgpu_wddm_adapter *adapter);
static NTSTATUS lifecycle_setup_ce_channel(osvgpu_wddm_adapter *adapter);
static NTSTATUS lifecycle_run_copy(osvgpu_wddm_adapter *adapter,
                                   const ULONG *source, ULONG *target, SIZE_T bytes);
static NTSTATUS lifecycle_setup_nvenc_channel(osvgpu_wddm_adapter *adapter);
static NTSTATUS lifecycle_probe_nvenc_channel(osvgpu_wddm_adapter *adapter);
