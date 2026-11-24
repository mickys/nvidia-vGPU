# Windows Vulkan loader milestone

Build with `make vulkan-icd BUILD=<absolute-output-directory>` using x64 MinGW
and Khronos Vulkan-Headers. Set `VULKAN_HEADERS` to the SDK include directory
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
