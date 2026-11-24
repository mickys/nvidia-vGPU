# Windows Vulkan loader milestone

Build with `make vulkan-icd BUILD=<absolute-output-directory>` using x64 MinGW
and Khronos Vulkan-Headers. Set `SDK_SHARED` to the Windows SDK shared
include directory containing `d3dkmthk.h` (tested with 10.0.26100.0). Set `VULKAN_HEADERS` to the SDK include directory
when the headers are outside `/usr/include`. Deploy
`osvgpu-vulkan-x64.json` and `osvgpu-vulkan-icd.dll` side by side. The manifest
resolves the DLL relative to itself. The DLL negotiates Windows ICD interface
versions 6–7 and implements the Vulkan 1.0 instance boundary.

Khronos documents the Windows x64 fallback discovery layout under
`HKLM\SOFTWARE\Khronos\Vulkan\Drivers` in the 64-bit registry view. The
value name is the absolute path to the JSON manifest and the type is
`REG_DWORD` with data `0` to enable it. For a driver package, prefer the
loader's per-adapter discovery via the device software key with
`VulkanDriverName` as a `REG_SZ` containing the absolute manifest path in the
driver store. Multiple absolute paths can use `REG_MULTI_SZ`. The x86
registry view and `VulkanDriverNameWow` are for a separate 32-bit package.
The build stages two files and performs no registration or installation.

For isolated replay, set `VK_DRIVER_FILES` to the absolute manifest path
in a non-elevated x64 process using a recent Khronos Windows loader.
`make BUILD=<absolute-output-directory> <absolute-output-directory>/test_vulkan_icd.exe`
builds the probe. Run it in `direct` mode with the absolute ICD DLL path,
then in `loader` mode with the absolute Khronos `vulkan-1.dll` path.
Run `missing` mode with the loader and a missing manifest override as the
discovery control. For public loader dispatch replay independent of
discovery, use `loader-direct` with the Khronos loader DLL path followed
by the ICD DLL path. This uses the loader's
`VK_LUNARG_direct_driver_loading` extension. The Linux host replay builds the same common code as
a shared object and substitutes an ELF library path in the manifest.

DXGI enumerates WDDM adapter candidates for the loader's LUID-specific
callback. Candidates must match both LUID halves and the OSVGPU PCI
identity, exclude software adapters, and carry the OSVGPU description.
Both Vulkan enumeration paths return zero devices even on a matching
adapter. The ICD advertises zero instance/device extensions and layers.

Before exposing a physical device, implement and qualify the Vulkan 1.0
device and queue contract on the selected WDDM LUID. The first execution
milestone is an end-to-end device/context open, memory allocation/binding,
command recording and submission, fence completion, and CPU-visible
readback through public loader dispatch. Populate queried limits,
features, formats, queues and memory types from that backend. Join the
existing SPIR-V ingress at shader module/pipeline creation and qualify it
with an offscreen execution/readback test before advertising the device.

[Khronos loader and driver interface documentation](https://github.com/KhronosGroup/Vulkan-Loader/blob/main/docs/LoaderDriverInterface.md)

## Private WDDM queue probe

The shipped DLL exports `osvgpu_vulkan_probe_wddm(VkInstance, LUID)` with
the Windows calling convention and an NTSTATUS return. Call it with a
live instance created through the ICD's own GIPA and the LUID of the
selected DXGI adapter. It checks
the existing DXGI identity, opens that exact LUID with
`D3DKMTOpenAdapterFromLuid`, verifies the opened miniport's
`KMTQAITYPE_UMDRIVERPRIVATE` identity record, then creates a device and a
non-virtual context on node zero with the Vulkan client hint. It creates
two independent one-page buffer allocations. Each allocation uses the
miniport's byte-buffer private record and page-aligned system backing.
The probe sets `SynchronousDestroy` on `D3DKMTDestroyAllocation2` and frees
each page only after its allocation is reclaimed. Ordinary teardown
failures keep their handles live for retry. Device destruction waits
for retryable context and allocation cleanup, and adapter close waits
for device cleanup. The call returns the first failure.

A teardown returning `STATUS_INVALID_HANDLE` retires that token, so
cleanup can proceed with the other handles. If allocation destruction
returns that status, or allocation creation succeeds without providing
a handle, the probe leaves the page committed for the process lifetime.
Retired tokens and quarantined pages do not block independent probes.

Pending cleanup is serialized across the process. The next probe call
with any live instance retries only the remaining cleanup and returns
its status. Call again with the target LUID to start a fresh probe.
A matching private probe pins
the ICD module so pending state can survive instance destruction and
caller DLL unload. Obtain the entry through the DLL export table.
Vulkan dispatch and both physical-device enumeration paths retain
their loader-only behavior.

The fixture resolves the same compiled probe entry from its PE export
table and injects KMT callbacks and candidate matching. It checks
terminal and retryable teardown failures, retained backing and handles, cleanup
across instances, and the order of partial retries. The Windows direct
ICD test checks that the shipped entry rejects a null instance and an
unmatched LUID.

[Synchronous allocation destruction flags](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-_d3dddicb_destroyallocation2flags)

The miniport already registers the allocation-list Render and SubmitCommand
DDIs. Its private COPY_COLOR packet accepts RGBA8 surfaces with different
tiling layouts. The synchronous COPY_PAGE escape owns its staging and
completion inside the miniport. For a Vulkan buffer copy, the next gate
is a bounded buffer-copy Render packet with distinct source/destination
allocation-list entries, byte offsets and length validated against the
owned backing extents. Submit through `D3DKMTRender` on this context. Qualify returned command and allocation
list availability, KMD DMA dispatch, a queued completion signal followed
by a CPU fence wait, and mapped destination readback. Keep both
allocations alive until completion, and verify failure and device
teardown on the native adapter before publishing a Vulkan device.
