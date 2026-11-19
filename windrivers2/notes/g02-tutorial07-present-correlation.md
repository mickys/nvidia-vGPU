# Tutorial07 app-process presentation correlation

The G02 .325 comparison on NVIDIA DISPLAY2 produced 80/80 exact owned
desktop samples at 192×192 and 0/80 at 184×192. The first foreground
bursts showed the same split. Both sizes had successful Present(1,0)
calls and correct pre-Present staging images. The archived app logs show
the OSVGPU UMD loaded and a one-buffer, windowed RGBA8 UNORM discard
swap chain. They contain no request-correlated UMD callback entry. The
installed .325 source revision is unverified.

The probe's public swap-chain and app-owned back-buffer descriptors
provide dimensions, format and sample count. The 768-byte map stride in
both cases belongs to the CPU-readable staging copy. The public
descriptors do not publish either presentation allocation's pitch.
[Swap-chain GetDesc](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getdesc) · [Swap-chain GetBuffer](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getbuffer) · [D3D11 texture descriptor](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_texture2d_desc) · [D3D11 mapped subresource](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_mapped_subresource)

The current UMD registers `pfnPresent` and `pfnBlt` via the DXGI base
DDI table. The installed SDK's `dxgiddi.h` defines the rectangle in
`DXGI_DDI_ARG_BLT` as destination edges. OSVGPU's Blt implementation
reads the entire first source subresource with source origin (0,0) and
uses the two recorded pitches for its CPU copy. `DXGI_DDI_ARG_PRESENT`
has no rectangle. This UMD forwards the source, optional destination and
runtime context to `pfnPresentCb`. If Present is selected, any kernel
Present rectangle and the eventual submit or completion remain outside
the app-process record. A successful callback return cannot establish
visible completion.

## Record an app Present

The probe patch `tools/patches/tutorial07-present-correlation.patch` applies
to the archived G02 round 16 fixture's `visible.h` (SHA-256
`a7f21975e2769cd32053f584ab1d844cac663fb6cccfe35fcb1fe94e56755671`).
It brackets the existing Present with QueryPerformanceCounter and logs
phase, PID, TID and both ticks. Apply with `patch -p1` from the copied
fixture directory and use the fixture's existing build command.

For a separately authorized native run with a qualified signed UMD,
set `OSVGPU_PRESENT_TRACE=1` in the Tutorial07 process environment
before device creation. Enable ETW provider
`{922f7743-a85b-4eb7-8eed-918618c46065}` at level 4 before launch.
The provider uses a manifestless Unicode EventWriteString payload.
Preserve the raw ETL and event headers. Match the event header's PID and
TID to the probe marker and require the entire callback QPC interval
to fall inside that single app Present interval. Keep every match in
order. A missing match, lost event, unmatched thread or incomplete
capture leaves callback selection unresolved. The scope is synchronous
app-process execution. The trace emits no kernel or DWM records and
does not use the legacy trace file.
[QueryPerformanceCounter](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancecounter) · [ETW EventWriteString](https://learn.microsoft.com/en-us/windows/win32/api/evntprov/nf-evntprov-eventwritestring)

Each completed UMD callback reports the return HRESULT, DDI flags,
source/destination subresources and a descriptor tuple of
`widthxheight,pitch,storage_format,layout_flags,pitch_origin`. Origin 1
is computed at UMD resource creation, 2 is imported UMD metadata, 3 is
imported standard-allocation metadata and 4 is imported primary metadata.
Origin 0 is unknown, with an all-zero tuple for an absent or unresolved
resource. Compare the destination edges where `dst_rect_present=1`.
`runtime_called=1` means the Present callback invoked the runtime's
PresentCb. Records contain no allocation handles, addresses or pixels.

## Offline comparison

The UMD harness calls the two driver callbacks with fixtures for
192×192 and 184×192. Its actual UMD-created source descriptors have
pitch 768 in both cases. Its opened standard destinations deliberately
supply tight metadata pitches of 768 and 736 respectively. Blt copies
correctly with both strides. The harness checks each event's
descriptors, origins, rectangle presence, HRESULT and nested QPC
interval. Its PresentCb rejection is injected solely to verify reporting.

The portable 2D encoder accepts 192×192 with a 768-byte destination
pitch, rejects 184×192 with a 736-byte destination pitch before emitting
any words and accepts 184×192 at pitch 768. Both accepted cases emit
49 words. The current miniport also checks 64-byte pitch alignment
before 2D setup and aligns shadow, staging and GDI allocation pitches
when it reports those pitches to DXGKRNL. These source and fixture
results identify a concrete path to distinguish in the next trace.
Neither width is inherently rejected by the tested Blt and 2D paths.
No native selection, destination layout or root cause is established
for .325.
