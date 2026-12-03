/* SPDX-License-Identifier: MIT */
/* Substitute hardware launch and snapshot observation at their call boundaries. */
static NTSTATUS fence_start_graphics_packet(osvgpu_wddm_adapter *,
                                            const osvgpu_wddm_submit_packet *);
static void fence_queue_graphics_snapshot(osvgpu_wddm_adapter *);
static void fence_queue_graphics_timeout_snapshot(osvgpu_wddm_adapter *, ULONG, ULONG,
                                                 ULONG, ULONG, ULONG);
