# ImGui D3D12 startup on artifact 8c344351 and the work5 candidate

The c04 application probe used the project UMD on the nvumd-discover build at ea28fda2. FL 11_0 device, feature-level query, direct queue, allocator, list and RGBA8 target creation all succeeded. The next call, RTV descriptor-heap creation, returned 0x8007000e. The earlier c01 ImGui process returned 1 with empty stdout and stderr. Its source requests the RTV heap immediately after device creation. That makes the same failure likely there. The captured c01 run cannot identify the call.

At ea28fda2, osvgpu_umd_d3d12_device.inc lines 418 and 202 assign the generic private size of one pointer (8 bytes on x64). Lines 441 and 207 answer the descriptor-stride query with 32 bytes. Line 427 assigns pfnCreateDescriptorHeap to osvgpu_d3d12_cannot_create, which returns E_OUTOFMEMORY at line 190 for every type. Work2.patch lines 391–392 replace both the private-size and creation callbacks. The current osvgpu_umd_d3d12_target.inc lines 14 and 41–43 return the complete heap object size, allocate zeroed CPU descriptor storage and return S_OK on success. A shader-visible heap takes the mapped GPU allocation branch. Work5 also checks these calls through the WDK-typed device table.

## Calls in execution order

“Works” denotes the specific c04 native observation. “Build-only” denotes a compiled implementation with native execution pending for the indicated sequence. Host coverage is named separately. The packed v2 example creates a hidden window, uses two frame contexts and two swap-chain buffers, and reads back its last frame. Its normal loop submits and signals without calling Present or waiting on the latency handle. The 633 probe additionally exercises those public DXGI operations in a visible window.

| API operation | Work5 status | Evidence or dependency |
|---|---|---|
| D3D12CreateDevice at FL 11_0 and FEATURE_LEVELS | Works | c04 selected the project adapter. Probe 633 also checks the identity of the default adapter chosen like ImGui. |
| CreateDescriptorHeap RTV, GetDescriptorHandleIncrementSize, GetCPUDescriptorHandleForHeapStart | Build-only | Deployed creation was unsupported. Work2 supplies the CPU-backed heap. Probe uses two descriptors and NodeMask 1. |
| CreateDescriptorHeap shader-visible CBV/SRV/UAV and CPU/GPU start handles | Build-only | 64 descriptors. The DDI test exercises both heap types and their handles. |
| Direct CreateCommandQueue, CreateCommandAllocator and CreateCommandList | Works | c04 saw all three return S_OK. Per-frame reuse, Reset and Close are build-only. |
| CreateFence, CreateEvent, Signal and SetEventOnCompletion | Build-only | Fence waits for the upload and both rendered frames have finite timeouts. |
| CreateSwapChainForHwnd, FLIP_DISCARD, SetMaximumFrameLatency, GetFrameLatencyWaitableObject | Build-only | DXGI owns the swap chain and waitable handle. Two implicit-size buffers initially, three after resize. |
| GetBuffer and CreateRenderTargetView | Build-only | c04 independently created a committed render target. It stopped before RTV creation. |
| D3D12SerializeRootSignature, CreateRootSignature, CreateGraphicsPipelineState | Build-only | Runtime serializer v1, VS b0 root constants, PS t0 table, static s0 linear clamp, packed RGBA8 vertex color, source-alpha blend, no depth. |
| Map/Unmap upload VB and IB, GetCopyableFootprints, Map font upload, CopyTextureRegion and CreateShaderResourceView | Build-only | Host encoder exercises font transfer. Guest checks the sampled font and vertex color. |
| ResourceBarrier, PSO, descriptor heaps, OM/RS/IA and root bindings | Build-only | Projection DWORDs become an immutable CBV backing per distinct value set. A submitted slot holds references through retirement. |
| DrawIndexedInstanced and scissor | Build-only | Host encodes twelve draws with nonzero base vertex and first index. Long lists split into ordered submissions. |
| Readback copy, fence wait, Map | Build-only | Guest checks a green interior pixel and a black pixel outside the scissor in each frame. |
| Present(1,0), frame-latency wait and ResizeBuffers | Build-only | Windowed composition resolves to BGRA. Miniport accepts a one-source redirected flip and orders its completion. Host checks the packet. DWM consumption, event signaling and resize need native execution. |
| Stereo, multiplane redirected flips | Unsupported | Outside this sample’s swap-chain description. |

## Startup features

The public queries go through D3D12Core. The probe prints HRESULTs and returned values even when a later frame call fails. bgfx also queries newer OPTIONS structures and selects paths based on the answers. Its executable has no result for this candidate. [Microsoft feature queries](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_feature)

| Query | Driver answer or probe expectation |
|---|---|
| D3D12_OPTIONS | ResourceBindingTier 1 and ResourceHeapTier 1. |
| ARCHITECTURE1 | Discrete memory, UMA and CacheCoherentUMA false. UMD reports PCIe IO coherence. Probe prints the runtime’s IsolatedMMU bit. |
| FEATURE_LEVELS | Highest supported level 11_0. |
| SHADER_MODEL | 5.1. ImGui compiles shader model 5.0 bytecode. |
| ROOT_SIGNATURE | The DDI accepts v1.1 root descriptors. The guest separately asks the runtime for HighestVersion and creates the sample’s serialized v1 signature. |
| GPU_VIRTUAL_ADDRESS_SUPPORT | UMD reports 40 bits per resource. KMD GPU MMU advertises a 40-bit address space. Probe prints both public limits. |
| FORMAT_SUPPORT | RGBA8 and BGRA8 render, blend, sample and display. RGBA8 also supports vertex fetch. D32 has a depth resource and DSV path. Probe checks the public depth-stencil bit. |

The windowed flip path shares the resolved surface with DWM. The UMD returns the present context and allocation handle. The KMD records an ordered DMA completion for the composed present. The host test checks the miniport packet and rejected inputs. Whether the compositor uses this route on the deployed guest remains open. [Microsoft flip model](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-flip-model) · [Displayable heaps](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_heap_flags) · [Miniport present arguments](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgkarg_present)
