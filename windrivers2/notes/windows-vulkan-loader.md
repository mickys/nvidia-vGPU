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
Both ordinary Vulkan enumeration paths return zero devices even on a matching
adapter. The ICD advertises VK_KHR_get_physical_device_properties2 as an
instance extension and no instance layers; this metadata does not expose a
physical device.

Before exposing a physical device, implement and qualify the Vulkan 1.0
device and queue contract on the selected WDDM LUID. The first execution
milestone is an end-to-end device/context open, memory allocation/binding,
command recording and submission, fence completion, and CPU-visible
readback through public loader dispatch. Populate queried limits,
features, formats, queues and memory types from that backend. Join the
existing SPIR-V ingress at shader module/pipeline creation and qualify it
with an offscreen execution/readback test before advertising the device.

[Khronos loader and driver interface documentation](https://github.com/KhronosGroup/Vulkan-Loader/blob/main/docs/LoaderDriverInterface.md)

## Transfer queue backend step

`osvgpu_open_wddm_transfer_queue` is a reusable private backend operation. It
opens the selected LUID, verifies the miniport identity and buffer-copy feature,
creates a KMT device and a Vulkan-hint context on node zero, and requires a
command buffer and two allocation-list slots. The controlled KMT fixture tests
success, feature rejection, short context buffers, and cleanup; the existing
private probe then submits and reads back a copy through that queue. The typed
controlled physical-device handle now admits one transfer queue on that private
path. It retains command/allocation views through context lifetime, copies the
caller allocator, and frees each caller device allocation once, including a
partial-create failure. No ordinary public enumeration exposes this handle.

Public physical-device enumeration remains empty. The controlled typed path
permits `vkCreateDevice`, `vkDestroyDevice`, `vkGetDeviceQueue` and
`vkGetDeviceQueue2` for one private transfer queue after adapter qualification;
`vkGetDeviceProcAddr` exposes the destroy and queue getters, not `vkQueueSubmit`.
A failed teardown is retried on a later valid create; without another create,
pending KMT state remains until process exit. Module-pin failure was not tested,
so unload safety in that failure case is unverified. Public device admission and
native GPU execution still need Vulkan command and synchronization semantics,
accurate queue/memory/format/limit queries, and loader-level execution evidence.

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

The private copy probe requires a miniport built with
`OSVGPU_INTERNAL_VULKAN_BUFFER_COPY=1` and the matching adapter feature bit.
The switch defaults to zero. The selected LUID's node-zero context must
return writable command and allocation lists. The probe submits one 4096-byte
copy through `D3DKMTRender`, with the source as a read reference and the
destination as a write reference. The miniport checks both kernel allocation
references, their pinned extents and the aligned byte ranges, then uses the
existing 2D SRCCOPY encoder with pitch-linear RGBA8 storage and the existing
graphics DMA queue. The kernel derives the host virtual addresses from the
allocations. The scheduler references retain the allocations and require no
relocation of these host addresses.

The graphics queue retires the DMA fence only after both its hardware
semaphore and GPGET are visible. The probe requests an ordered CPU event
with `D3DKMTSignalSynchronizationObjectFromGpu2` on the copy context and leaves
`SignalAtSubmission` clear. It waits up to two seconds for the event, then
locks the destination allocation for synchronized CPU read access and compares
the bytes from the mapping returned by KMT. Any failure before the lock skips
comparison. Cleanup uses synchronous allocation destruction and retains live
handles and backing on retryable errors. A call that only completes pending
cleanup returns `STATUS_RETRY`.

The ICD callback replay checks the real export and models event signaling and
mapped readback. The C6 replay exercises the miniport's Render and Submit
bodies with modeled hardware fence completion. Native qualification still
requires confirming that DxgKrnl supplies usable legacy lists on the Vulkan
context, hands SubmitCommand the supported zero-start DMA mapping, processes
the queued event after retirement, and exposes the same host-written bytes
through the destination lock. The same-format linear SRCCOPY must preserve
every byte on the native engine. The private probe propagates the actual KMT
status if submission, signaling, or mapping is unavailable. The public Vulkan
device count remains zero.

[Queued CPU event flags](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-_d3dddicb_signalflags)
[GPU queue signal](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/nf-d3dkmthk-d3dkmtsignalsynchronizationobjectfromgpu2)
[Destination allocation lock](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/nf-d3dkmthk-d3dkmtlock)

## Native private copy qualification

Build the x64 runner and ICD together from the same source revision.

```sh
make BUILD=<absolute-output-directory> SDK_SHARED=<sdk-shared-directory> \
  vulkan-icd vulkan-copy-probe
```

Build the matching WDDM package with `OSVGPU_INTERNAL_VULKAN_BUFFER_COPY=1`.
Native Windows needs the package's `osvgpu-wddm.cat` trusted under the target's
kernel driver policy, covering the exact INF and final package payload. Take
the SHA-256 values from the verified release manifest after signing and
packaging. Record the source revision, gate setting, and the runner, ICD, INF,
catalog and miniport digests. The private runner loads the ICD directly and
requires no Vulkan loader registration.

On the authorized Windows system, bind the verified package to the intended
display PnP instance and reboot into that binding. Capture the boot time, PnP
instance and published INF binding, verify the Driver Store payload and catalog,
and record the exact DXGI adapter LUID from this boot. Use the absolute miniport
path from the bound service and the SHA-256 of the final miniport payload.
Keep the binding and files unchanged from boot through the probe. The runtime
path and file digest attest the resolved on-disk image associated with the
loaded kernel module. The reboot and package receipts establish which bytes
were supplied at load time.

Run once from a fresh elevated x64 process with SeDebugPrivilege available.
`HIGH:LOW` consists of exactly eight hexadecimal digits per LUID half.

```powershell
& $runner $adapterLuid $absoluteIcdPath $expectedIcdSha256 `
    $absoluteMiniportPath $expectedMiniportSha256
$probeExit = $LASTEXITCODE
```

Save stdout, stderr and `$probeExit` with the boot and package receipts. The
runner checks both LUID halves and the DXGI hardware identity, maps the LUID
to its display device service, resolves the configured and uniquely loaded
miniport path, and checks the private miniport record and copy feature bit
on that LUID. It holds both image files open without write or delete sharing,
verifies both hashes and checks that the loaded ICD owns the dispatch
functions and the private export.

A native pass requires exit zero and
`PrivateCopy NTSTATUS=0x00000000 VerifiedReadbackBytes=4096` after the native
identity receipts. That export status means the ordered CPU event arrived,
all bytes matched through the synchronized KMT mapping, and teardown
succeeded. Every other status fails qualification, including `STATUS_RETRY`.
Offline runs using injected adapter identity and KMT callbacks identify
themselves as `Execution=offline-fixture`.
