# Standard surface metadata

G04 `.230` installs with PnP Code 0 and passes 32 frames / 64 real GPU clears
with readback through runtime LockCb mappings. Display activation still
returns Win32 31 after validation succeeds.

The activation trace `g04-dxg-ccd-230-20261116T182208.etl` contains 98,553
events. AzureTriage includes four errors saying the driver returned zero sizes
for both allocation and resource private data. The last standard allocation
request recorded by the KMD is type 2 (shadow surface), result success. The
source returns both sizes zero for shadow, staging, and GDI surfaces. This
is a concrete defect; attribution of the entire activation failure is pending.

Microsoft's [standard allocation structure documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgkarg_getstandardallocationdriverdata)
allows either private-data size to be zero, but forbids both. Size-only calls
must also preserve the surface description supplied in the union.

Candidate `.231` supplies a 40-byte standard-surface description. A distinct
magic separates non-primary standard surfaces from shared primaries. Creation,
opening, full aperture map/unmap, and GPU backing use the same retained VidMm
page ownership path as the existing primary implementation. Supported formats
are the existing 32-bit RGB/BGRA layouts. Unsupported GDI ownership variants
(existing system memory, cross-adapter, lookup table) return failure.

The same trace includes two display-broker ALPC timeouts and UMD file-version
open failures. Adapter attribution of the latter is not established. Frequent
clock-calibration unsupported returns produce diagnostic noise. These findings
must not be conflated with the standard-allocation defect.

Local evidence is under ignored `notes/evidence/wddm-20261116/g04-230/`.
`.231` build and signatures pass; runtime validation is pending.

The standard-surface implementation preserves separate `is_standard` and
`is_primary` flags, so shadow/staging allocations use standard metadata and
page ownership without being accepted as display primaries. Only complete
aperture mappings remain supported. This change does not implement general
GDI rendering, partial paging, or hardware scanout.

Runtime `.231`: installation Code 0. Windows activated OSVGPU 800x600 at
60 Hz; explicit SetDisplayConfig validation/apply both returned zero.
CommitVidPn received one path and a real primary allocation, and source
address/visibility succeeded. GDI type 6 now returned size 40 successfully.
This confirms progress beyond the standard-allocation rejection.

Presentation remains broken: interactive DXGI device/swapchain/RTV creation
succeeded on attached DISPLAY2, but the first frame never completed. A later
CreateAllocation returned STATUS_DEVICE_PROTOCOL_ERROR. The guest crashed
with PROCESS_HAS_LOCKED_PAGES (0x76). Recovery and dump inspection are pending;
no `.231` rendering-regression or stable-presentation claim is justified.

The recovered minidump is `PAGEDU64`, bugcheck `0x76`, parameters
`0, ffff8602cb0da080, 4b, 0`; SHA256
`0af978a4d5774925207f7b34262b10031c3f5158f61005fe82ceb6b300048a4e`.
For parameter 1 zero, [Microsoft documents](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/bug-check-0x76--process-has-locked-pages)
parameter 3 as the outstanding locked-page count: 75 pages here. That equals
a page-rounded 320x240x4 swapchain allocation. This is a useful correlation,
not definitive identification of the leaking MDL/process. Source retains
uncertain GPU backing after RPC failure, including process-charged locked
UMD pages; this is a concrete failure-lifetime issue to investigate.

Post-crash registry records RPC-poisoned=1 and failed allocation RPC header
sequence 6995 with pending primary/private results. Subsequent creates fail
before publication. Successful old registry values may survive driver
restarts: the completed-fence 64 counter is not a `.231` regression result.

G04 is recovered with the recorded no-vGPU XML; desktop and QGA work. The
absent target cannot be disabled with pnputil (1167, device not connected).
Keep it omitted until the protocol/locked-page failure is addressed. Original
XML remains on the host. No other guest or shared service was modified.
