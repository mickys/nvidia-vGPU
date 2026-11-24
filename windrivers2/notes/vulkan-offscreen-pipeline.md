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
