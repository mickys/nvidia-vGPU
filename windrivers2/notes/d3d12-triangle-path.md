# D3D12 triangle path in the internal 0062 interface

| DDI group | Status | Scope in the UMD |
| --- | --- | --- |
| Device | Implemented | Adapter negotiates the interface, creates the device and fills the core, list and queue tables. Unsupported slots have fallbacks. |
| Command list | Implemented in part | Private list storage, reset, close, immediate writes, buffer copies and copy-state transitions. The direct list records RTV clear, a single-stream position-only DrawInstanced, and pitched buffer/texture copies in both directions. Indexed draws support one position stream, a VS matrix and a sampled texture with a D32 depth target. |
| Command queue | Implemented for direct queues | Creates a context and paging queue and submits closed lists. |
| Pipeline state and root signature | Implemented in part | The root owns its parameter, range and static sampler arrays. Graphics PSOs retain vertex and pixel bytecode, blend, depth, raster, target and sampling state. The position-only path uses the package compiler to build SM89 programs and the C997 encoder to record the draw. |
| Heap and resource | Implemented in part | Committed buffers and single-mip, single-sample RGBA8 textures have pinned backing. Driver-selected RGBA8 render targets and D32 depth use hardware layouts. CPU-accessible buffer heaps support map and unmap. |
| Descriptor heap | Implemented in part | CPU-only heaps own host storage. Shader-visible heaps have mapped backing with CPU/GPU start handles. RTV and DSV descriptors support full-surface clears. SRV, CBV and sampler descriptors support copies, root tables, a direct root CBV and a static point/clamp sampler. |
| Fence | Implemented through runtime | The runtime owns the monitored fence. The UMD create callback is a placeholder and queue signal/wait return the physical adapter mask. |

The dispatch assignments are in `osvgpu_umd_d3d12_device.inc` and `osvgpu_umd_d3d12_queue.inc`. Resource layout checks and backing allocation are in `osvgpu_umd_d3d12_resource.inc`. The barrier probe exercises a copy destination becoming a copy source and checks the dependent copy after a queue fence.

The d3d12-pipeline probe clears a 64×64 target blue, draws a red triangle, transitions the texture, and checks the centre and corner bytes using the returned row pitch. Native pixel results are pending.

The textured-quad probes check four texels and a cleared corner after overlapping indexed draws. The 100-frame probe alternates the near quad’s orientation and submission order, waits for each fence and checks each readback. The DXGI table and direct-list Present callback still lack swap-chain presentation.
