# Opt-in preemption callback telemetry

Set `HKLM\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters\PreemptTelemetryEnable` to DWORD `1` before AddDevice. Absence or any other value disables capture. The adapter owns 256 nonpaged, append-only records. Each event makes one atomic reservation attempt; contention sets `lost`, and capacity sets sticky `overflow` and stops recording. There is no wait, slot reuse, or hot-path registry I/O.

The driver writes version 1 REG_BINARY values `StopDevicePreemptTelemetryV1` and `RemoveDevicePreemptTelemetryV1`, with corresponding `...Status` REG_QWORD values containing the `ZwSetValueKey` result. The binary is the native `osvgpu_preempt_capture` layout in `wddm.c`; all scalar fields are little endian on the supported x64 build. `instance_id` distinguishes adapter instances. Record `state == 2` is published; other states are unavailable. `sequence` is reservation order, not callback completion order. `time_ticks` is `KeQueryPerformanceCounter` ticks, not 100 ns. Event `status` is an NTSTATUS for `SYNC_RETURN`, a Boolean for QueueDpc, and zero otherwise. `call_id` pairs before and after notifications. SYNC_RETURN is request-scoped and has no notification call ID. Its status is the effective result, including STATUS_UNSUCCESSFUL if synchronization returns success without invoking the callback. DPC callbacks can coalesce QueueDpc calls, so DPC events use zero generation and call ID and cannot be joined to an individual request.

Stop and Remove are documented at PASSIVE_LEVEL by the WDK. Export checks IRQL and copies only acquire-observed published slots while the adapter allocation is still live. `inflight` marks a reserved slot without publication at the snapshot instant. A producer that began just before Stop can race the snapshot, so a missing late record is possible. No partial payload is exported. Remove exports again before freeing the adapter. Power loss or a failed registry write loses the in-memory evidence.

These records show request IDs, hardware-completed fence samples, and driver callback order. They do not prove scheduler settlement, DMA retirement beyond the sampled fence, or backing retirement.

Focused checks: `make test-c`, `python3 tests/test_wddm_fence_notification.py`, and the WDK `wddm-check` target. The native harness cannot validate DIRQL behavior; the WDK compile validates available declarations but not live guest behavior.

Pass the raw REG_BINARY payload to the Rust collector
`rounds_core::collectors::preempt_telemetry::decode`. It validates the reserved
zero header call counter and reads call IDs from the individual records. A
structurally valid snapshot reports incomplete evidence when reservation
contention, capacity, or an unpublished slot prevents a complete observation.
