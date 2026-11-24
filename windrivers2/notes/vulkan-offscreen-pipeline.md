# SM89 offscreen graphics pipeline prerequisite

The compiler DLL's private paired entry selects one vertex and one fragment
entry. The direct SPIR-V grammar requires standalone float32 vec4 user IO and
uses the same native generic slot for each location in both stages. The paired
entry requires every fragment input read by the selected entry to have a
matching vertex output store. Stage ownership transfers together on success.
The existing single-stage and DXBC exports keep their ordinals.

The private C997 builder consumes the linked pair plus resolved allocations.
Pack each shader as its 128-byte SPH followed by native code in a page-padded
allocation using `osvgpu_shader_image_pack`. The draw has one nonindexed
triangle list, one optional vertex binding, and one pitch-linear RGBA8 UNORM
color attachment. Its viewport uses positive Vulkan Y and depth [0,1], with
an in-bounds scissor and a single sample. Rasterization uses filled triangles
with culling, depth testing and blending disabled. The private orientation
override changes the emitted transform and leaves the WDDM draw convention
and packet validation intact.

The Wine fixture loads the compiler DLL, packs both images and decodes the
C997 pushbuffer using synthetic GPU addresses. The software Vulkan fixture
runs the same SPIR-V entries, viewport, scissor and vertex layout on Lavapipe.
Its readback checks interpolation, Y orientation and scissor coverage. Ada
execution still requires a native upload, submit, fence and readback replay.

The future Vulkan runtime must own and validate the device, map and upload
the shader and vertex allocations to the submitting GPU address space, pin
the mappings across completion, and arrange instruction and data visibility.
It must establish image storage and access state, clear or preserve the color
attachment according to the rendering operation, and synchronize color writes
with transfer/readback. It must submit through a supported queue, propagate
completion and device loss, and defer release until outstanding work has
retired. A loader/ICD dispatch path must connect those lifetimes and the
builder. This prerequisite adds no device advertisement or Vulkan capability
claims.

## Private scheduler submission

Set `OSVGPU_INTERNAL_SPIRV_SUBMIT=1` when building the qualification
miniport. Its Render DDI accepts one versioned, pointer-free packet and a
scheduler allocation list ordered as color target, packed VS, packed FS,
and optional vertex buffer. The hardware addresses come from the scheduler
allocation list. The target is its sole write reference. Render checks
backing, roles, shape and ranges, then emits a magenta clear followed by
one three-vertex draw into DMA. The ordinary SubmitCommand path queues
that DMA and signals the completion fence. The contract relies on DxgKrnl's
allocation-list lifetime and requires the caller to keep all allocations
and the context alive and resident through fence retirement. The offline
callback harness covers Render through mocked semaphore and fence completion.

## D3D10 runtime qualification caller

Build both the miniport and the UMD with
`OSVGPU_INTERNAL_SPIRV_SUBMIT=1`. The miniport reports the private scheduler
capability to the UMD. The probe opts in before creating its D3D10 device.
The UMD allocates a pitch-linear target for the exact 32-by-24 offscreen
fixture and accepts a single private Draw on that runtime device. The
probe consumes the unique CreateDevice receipt and uses its device generation
to arm the linked SPIR-V requests for the synchronous Draw callback on the
calling thread. Only that live DDI device can consume the request. The probe
checks that the returned draw receipt carries the same generation before
starting readback.

The runtime creates the immutable vertex buffer, render target and staging
texture. The UMD compiles the pair with the installed sibling compiler,
packs the shader images into two driver-owned allocations, and waits for
paging residency. It submits the packet with the four runtime allocation
references on the device's existing context through RenderCb. The UMD
retains the shader allocations until device teardown, including after an
ambiguous RenderCb failure. The probe keeps the context, vertex buffer and
render target alive through staging readback.

For native qualification use the SPIR-V fixtures from
`tests/spirv/{vertex,fragment}.spvasm` and the passthrough VS and
constant-color PS DXBC fixtures used by the geometry probe. The DXBC pair
provides valid fixed-function bindings for D3D10 Draw. The private submission
uses the separately compiled SPIR-V programs.

```text
osvgpu-d3d10-geometry-probe.exe --spirv vertex.spv fragment.spv UMD-SHA256 COMPILER-SHA256 vs_main.dxbc ps_main.dxbc staging.rgba
pixels --staging-rgba8 staging.rgba
```

The probe requires a unique 10de:26b1 adapter, checks the created device
against its LUID and verifies that the loaded DX10 UMD is the registered
file with the specified SHA-256. It verifies the sibling compiler by path,
file identity and SHA-256 as well. Pair these logs with the target's deployed
miniport identity. The probe unbinds the render target, calls CopyResource
and maps the staging texture for read. The UMD's blocking LockCb on the
linear source orders the copy after the GPU write. A blocking staging map
provides the rows, which the probe exports without pitch padding.

The production DLL callback replay runs the actual paired compiler and
checks descriptor/backing upload, paging waits, reference roles, packet
encoding, failure cleanup, and blocking copy/map ordering using runtime
callback doubles. The miniport replay covers its scheduler submission and
fence. Native Ada execution, real DxgKrnl synchronization and coherent
target contents require a hardware capture and comparison.
