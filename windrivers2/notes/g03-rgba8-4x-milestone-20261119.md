# G03 RGBA8 4× MSAA milestone

Round 5 established the FL10.1 contract and the ANGLE gate. The DDI reports
one quality level at 1× and zero at 4×, and leaves the multisample
render-target bit clear. The independent public resolve bit on .330
does not establish a working resolve. This milestone keeps the DDI
responses and WDDM allocation admission at 1×.

## Storage and operations

- Mesa NIL 26.3.0 maps 4× to a 2×2 sample grid. Within pixel `(x,y)`,
  sample `s` is at `(2*x + (s & 1), 2*y + (s >> 1))`. These are
  memory addresses in sample space. Coverage uses programmable fractional
  sample positions. NVK requires block-linear storage for multisampled
  targets and programs target width in pitch elements and height in
  sample rows. The render area stays in pixels. This implementation
  uses the driver's existing uncompressed one-GOB RGBA8 tile geometry.
  It checks doubled dimensions and the existing allocation byte cap.
  For example, a 9×5 image needs 18×10 samples, a 128-byte pitch and
  2048 bytes before WDDM page rounding. [Mesa NIL] · [NVK draw]
- NVIDIA's open 535 C997 class defines the 2×2 AA mode as value 2 in
  `SET_ANTI_ALIAS`. The internal clear encoder selects that mode and
  emits block-linear RGBA8 with a sample-space target extent and
  pixel-space clear rectangle. It uses the existing color clear MME
  and checks backing pitch, size and GPU VA bounds. Its packet is
  covered offline and has no WDDM submission path. [NVIDIA C997] · [NVK draw]
- The software resolve averages four UNORM samples per channel and rounds
  to the nearest byte, with ties rounded up. It takes disjoint CPU-owned
  mappings and writes a linear 1× destination within the supplied pitch
  and byte bound. NVK uses a meta shader for color average resolve. A
  Windows implementation could use a synchronized CPU path for eligible
  mappings or a GPU resolve with sample-aware texture descriptors. The
  current 2D copy does no sample reduction. [NVK resolve] · [Mesa resolve]
- WDDM has backing for ordinary block-linear color textures in pinned
  system pages. Its allocation descriptor encodes tiled mip count and
  pixel extents but carries no MSAA layout. KMD validation recomputes the
  1× layout and DescribeAllocation reports 1× quality 0. The 4× storage
  helper proves the byte calculation. The actual backing kind and GPU
  address interpretation for 4× on the Windows vGPU still require a
  candidate test.
- To wire the native path, use explicit sample metadata in the resource
  contract and validate it in allocation and RTV creation. The draw
  pipeline currently writes 1× AA state and observes only sample-mask
  bit zero. It needs matching target, raster, sample-location and mask
  state, including transitions back to 1× and compatible attachments.
  The missing `pfnResourceResolveSubresource` must validate the resource
  pair, format and subresources and order the resolve with rendering.
  For the CPU path, follow the existing copy path's pending-work submit
  and allocation lock/unlock pattern and verify GPU completion and
  visibility in both directions. DXGI's shared-resource resolve entry
  serves a different purpose. Qualify allocation, render, and resolve
  on the same installed candidate before advertising 4×. Multisample
  loads and compatible depth require their own qualification.

## Evidence

The offline tests check known sample offsets across both GOB boundaries,
sample uniqueness, four-channel averaging, padding and undersized
buffer rejection. The wire test verifies the clear packet fields and
rejects an undersized allocation and a 1× pitch. These tests and the
Wine harnesses execute on the CPU.

The native `osvgpu-d3d11-rgba8-4x-test.exe` selects an explicit adapter
and requests FL10.1. With `--warp`, it created a 19×11 4× source, resolved
a clear, drew a full-screen triangle with sample mask 0x5, then resolved
again. Both staging reads matched all 209 pixels and the probe exited
0. WARP executed the D3D11 path in software. With `--nvidia`, G03 .330
reported zero quality levels and the probe exited 2 before allocation,
clear, draw, or resolve. No round-6 test executed NVIDIA GPU rendering
or resolve. No candidate was installed. The scratch directory was
removed and the existing G03 package, policy, Code 0, EFI, TPM, mdev and
disk identities matched the before snapshot.

[NVIDIA C997]: https://github.com/NVIDIA/open-gpu-kernel-modules/blob/535.309.01/src/common/sdk/nvidia/inc/class/clc997.h
[Mesa NIL]: https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-26.3.0/src/nouveau/nil/image.rs
[NVK draw]: https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-26.3.0/src/nouveau/vulkan/nvk_cmd_draw.c
[NVK resolve]: https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-26.3.0/src/nouveau/vulkan/nvk_cmd_meta.c
[Mesa resolve]: https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-26.3.0/src/vulkan/runtime/vk_meta_blit_resolve.c
