# Plan5 calibrated timestamps prerequisite

Khronos `VK_KHR_calibrated_timestamps` and `VK_EXT_calibrated_timestamps` require the `DEVICE` time domain and at least one non-device domain whenever supported. The device domain must match the same monotonic timer used by `vkCmdWriteTimestamp` on all timestamp-capable queues. This ICD has no qualified native device timestamp producer and does not establish that guarantee. It therefore does not advertise either extension or resolve either public command alias. A QPC-only or host-only implementation would be an incomplete extension and would misrepresent calibration as device correlation.

This change adds a private host prerequisite: bracket one QPC sample with before/after QPC reads, return the middle value in raw QPC counter ticks (the Windows Vulkan host-domain unit), and compute a strictly positive maximum deviation in nanoseconds by converting the measured bracket width with `QueryPerformanceFrequency`, rounding upward. It rejects failed reads, nonpositive frequencies, inconsistent frequency samples, nonmonotonic brackets, and overflow. Work is bounded to three reads. These reads alone do not establish device correlation: a future device sample must be taken within the same bracket for its width to bound correlation error. The conversion accepts every result representable in uint64_t, including when the intermediate product would overflow. Fixture tests exercise conversion, positive deviation, exhausted samples, and changing frequency. The private helper is not wired into Vulkan dispatch until a real monotonic device timestamp source and cross-queue consistency are qualified.

Spec reference pages consulted:

- `vkGetPhysicalDeviceCalibrateableTimeDomainsKHR`: count-only query and `VK_INCOMPLETE` truncation behavior; EXT spelling is equivalent.
- `vkGetCalibratedTimestampsKHR`: output deviation is strictly positive nanoseconds; input domains must be unique; EXT spelling is equivalent.
- `VkTimeDomainKHR`: device ticks use `timestampPeriod`; Windows QPC domain returns raw `QueryPerformanceCounter` units.
- Khronos `VK_EXT_calibrated_timestamps` feature description: device domain always available, and device plus one other domain are mandatory for extension support; calibration samples should be bracketed to report maximum deviation.

The public ICD extension enumerators retain their prior count/truncation behavior. Tests verify that both timestamp extension names and both physical-device and device command aliases remain absent from dispatch. No extension alias parity is claimed as implemented: alias parity is intentionally gated with the extension pending device-domain support.
