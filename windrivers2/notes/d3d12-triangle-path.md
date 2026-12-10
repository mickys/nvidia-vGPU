# D3D12 triangle path in the internal 0062 interface

| DDI group | Status | Scope in the UMD |
| --- | --- | --- |
| Device | Implemented | Adapter negotiates the interface, creates the device and fills the core, list and queue tables. Unsupported slots have fallbacks. |
| Command list | Implemented in part | Private list storage, reset, close, immediate writes, buffer copies and copy-state transitions. DrawInstanced and CopyTextureRegion are missing. |
| Command queue | Implemented for direct queues | Creates a context and paging queue and submits closed lists. |
| Pipeline state and root signature | Implemented in part | The root owns its parameter, range and static sampler arrays. Graphics PSOs retain vertex and pixel bytecode, blend, depth, raster, target and sampling state. Executable graphics shader generation and draw submission are missing. |
| Heap and resource | Implemented in part | Committed buffers and single-mip, single-sample RGBA8 textures have pinned linear backing. CPU-accessible buffer heaps support map and unmap. |
| Descriptor heap | Stub | Creation refuses the request. Start handles return zero, so an RTV cannot be bound for the triangle. |
| Fence | Implemented through runtime | The runtime owns the monitored fence. The UMD create callback is a placeholder and queue signal/wait return the physical adapter mask. |

The dispatch assignments are in `osvgpu_umd_d3d12_device.inc` and `osvgpu_umd_d3d12_queue.inc`. Resource layout checks and backing allocation are in `osvgpu_umd_d3d12_resource.inc`. The barrier probe exercises a copy destination becoming a copy source and checks the dependent copy after a queue fence.
