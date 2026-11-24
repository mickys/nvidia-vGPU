# D3D11.0 device table

The WDK 10.0.26100.0 header `um/d3d10umddi.h` associates interface
`D3D11_0_DDI_INTERFACE_VERSION` (0x000b000a) with
`D3D10DDIARG_CREATEDEVICE.p11DeviceFuncs` and `D3D11DDI_DEVICEFUNCS`.
The non-PSGP table has 150 slots. The four recycle callbacks at slots
146–149 (zero-based) were added in build 2. A future table writer must
bound writes by the negotiated build if it also supports an earlier build.

`OpenAdapter10_2` exposes version enumeration and caps and uses the
same device creation gate as `OpenAdapter10`. With D3D10 graphics enabled,
the default build offers Win7 and Vista 10.1 followed by Win7 and Vista
10.0. Disabling 10.1 leaves the two 10.0 entries. Disabling D3D10 graphics
makes enumeration return zero entries. The device-create interface gate
admits the configured 10.x variants and rejects 11.0 before initializing
driver storage or writing the device table. Pipeline support reports 10.1
with the 10.1 toggle and 10.0 otherwise. Shader and threading caps are zero.

The live 10.x table builders use `osvgpu_umd_device_slots.inc` for 91
assignments whose WDK callback types also match 11.0. This includes
the 10.1 blend-state size and create callbacks and the two resource
conversion callbacks. Resolve retains its private RGBA8 4x gate, so the
default DLL provides 90 of these callbacks. The ABI fixture reads the
real 10.1 table from the production DLL, checks member types, and assigns
them by name into the WDK 11.0 structure. It invokes format support,
blend sizing and device teardown through that structure. It also verifies
the public version list, pipeline cap and 11.0 creation rejection.
The projection verifies ABI reuse. Each reused callback still needs
qualification for any new resource types, stages and feature limits it
will receive at 11.0.

The typed 11.0 resource size and create callbacks project equivalent
descriptors into the existing 10.x validator and backing path. Both check
the backing layout and allocation limit before allocation. The 11.0 pair
rejects structured and raw buffers, indirect-argument and UAV resources,
decoder bind flags, and unsupported dimensions and formats. The
11.0 resource descriptor ends at ByteStride. DecoderBufferType and
TextureLayout are later-version fields. Rejected descriptors leave
private storage and primary driver
flags untouched. Backing failures report the runtime error and clear the
11.0 private object. The fixture binds the pair into the WDK 11.0 table
and compares initialization with the live 10.0 and 10.1 callbacks.

The typed 11.0 SRV size and create callbacks reuse the existing 10.x
format, backing and range checks for typed buffers, 1D and 2D textures,
and a single cube starting at face zero. The 11.0 union also includes
BufferEx and Tex3D, which this pair rejects. 11.0 sizing also requires
supported sampling backing for arrays. The fixture exercises the
11.0 descriptor at a guard-page boundary and compares view initialization
and destruction with the live 10.x callbacks.

The typed 11.0 DSV size and create callbacks share the 10.x backing and
subresource checks. They accept writable Texture2D views of matching
depth-stencil backing at mip zero and array slice zero, with one slice.
The 11.0 descriptor places Flags before the texture union. Both callbacks
reject all flag bits, including read-only depth and stencil, because draw
and clear lack per-view write protection. Failed creation preserves private
storage and the view list. The fixture checks the guarded WDK ABI and compares
view initialization and destruction with the live 10.x D24S8 callbacks.

The typed 11.0 `pfnSetRenderTargets` occupies slot 30 of the WDK table.
The callback shares the 10.x RTV/DSV binding checks and accepts empty
UAV updates and arrays of null UAV handles. It validates the UAV span
and update hint against the WDK bounds and examines every supplied
handle. Initial counts apply only to supported counter or append UAVs.
A rejected call reports a device error and preserves the attachments
and draw state. The 11.0 slot is exercised through the private fixture.

The WDK 10.0.26100.0 device tables for 10.0, 10.1, 11.0, 11.1 and
later WDDM variants retain the typed `pfnDynamicResourceMapDiscard` and
`pfnDynamicResourceUnmap` pair. Microsoft documents that the runtime can
use this pair for shader-resource buffers as well as dynamic textures.
The resource validators currently admit CPU-write dynamic buffers.
Dynamic textures, raw buffers and structured buffers remain outside
the supported resource set.

The pair is installed in the live 10.x tables and projected into the 11.0
ABI fixture through the same slot list. CreateDevice requires a core-layer
SetErrorCb before publishing the table because the void Map and Unmap
callbacks report failures through it. The pair accepts WRITE_DISCARD on
subresource zero. The UMD submits pending work, then takes a whole-allocation
write lock with both GPU synchronization bypass flags clear. VidMm orders
reuse after existing allocation references, including GPU reads. The
allocation and its backing retain their identity. The driver requests
neither renaming nor preservation of old contents. An optional nonblocking
lock reports the DDI busy result without publishing a pointer. A failed
unlock after a successful lock leaves ownership recorded for resource
destruction. Wine fixtures model the runtime callbacks and verify flags,
ordering and error paths. Native VidMm fence behavior and runtime dispatch
still require Windows qualification.

[ResourceMap](https://learn.microsoft.com/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_resourcemap)
and [Lock flags](https://learn.microsoft.com/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-_d3dddicb_lockflags).

## Resource minimum LOD

The internal 11.0 resource table wires slot 144, SetResourceMinLOD.
The creation pair accepts RESOURCE_CLAMP for single-layer, single-sample
RGBA8/BGRA8 shader-only 2D textures on the existing backing path. The
callback stores the resource-relative value. A draw with one PS 5.0
Texture2D SRV and one ordinary point/linear mip sampler can encode a
nonempty view-relative clamp in the existing sampler descriptor. Subtract
MostDetailedMip before encoding. If the resource bound exceeds the sampler's
maximum, raise both encoded bounds to the resource bound. The draw-local
packet preserves the bound sampler and the view's image descriptor.

The packet path rejects an empty view rather than reading its last mip.
The existing packet has no way to encode the required format-aware
out-of-bounds result. Other shader operations and shared sampler bindings
need access-specific clamp handling. Native pixel readback still needs
to verify explicit TEX levels (including LOD zero), gradients, and
clamps on nonzero-first-mip views. Public FL11 remains disabled.

[D3D11 functional specification §5.8](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm#58-per-resource-mipmap-clamping)

## Unresolved slots

| Group | Work for the 11.0 table |
| --- | --- |
| Changed legacy signatures | Typed relocation. |
| Legacy gaps | DrawAuto and SetTextFilterSize. Audit runtime reachability and feature requirements before assigning any existing handler. |
| Stream output and indirect draw | GS-with-stream-output size/create and both indirect draw callbacks. DrawAuto also needs stream-output counts. |
| Tessellation and shader interfaces | HS and DS create and binding, tessellation shader sizing, and shader-with-interfaces callbacks for PS, VS, GS, HS, DS and CS. |
| Compute and UAVs | CS creation and binding, UAV size/create/destroy, integer and float clear, CS UAV binding, direct and indirect dispatch, and structure-count copy. Active OM UAV binds also need support. |
| Resource LOD | Empty-view shader results, per-instruction SRV access and SRV/sampler pairing, plus native TEX qualification. |
| Deferred contexts and command lists | Nine slots gated on command-list caps, including execution, handle and storage sizing, create, abandon and destroy. Four additional recycle slots are gated on build-2 command-list caps. |
| PSGP | ResetPrimitiveID and SetVertexPipelineOutput belong to the conditional rasterization-only layout. |

Public 11.0 admission also needs matching runtime callback and DXGI
contracts, validated shader and resource semantics, and an end-to-end
feature-level gate as specified in PLAN4.
