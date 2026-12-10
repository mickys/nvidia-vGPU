# D3D11 device DDI inventory

Slots follow the Windows 10.0.26100 d3d10umddi.h hardware ABI (D3D10PSGP disabled). The 11.0 column follows osvgpu_init_11_table with OSVGPU_INTERNAL_D3D11_DDI enabled. Implemented means the callback handles a supported case. Feature, format and resource restrictions still apply. The d3d11-ddi profile offers the 11.1 interface first and reports 10.x pipeline levels.

| Device callback | D3D11.0 | D3D11.1 |
|---|---|---|
| `pfnDefaultConstantBufferUpdateSubresourceUP` | implemented | implemented |
| `pfnVsSetConstantBuffers` | implemented | implemented |
| `pfnPsSetShaderResources` | implemented | implemented |
| `pfnPsSetShader` | implemented | implemented |
| `pfnPsSetSamplers` | implemented | implemented |
| `pfnVsSetShader` | implemented | implemented |
| `pfnDrawIndexed` | implemented | implemented |
| `pfnDraw` | implemented | implemented |
| `pfnDynamicIABufferMapNoOverwrite` | implemented | implemented |
| `pfnDynamicIABufferUnmap` | implemented | implemented |
| `pfnDynamicConstantBufferMapDiscard` | implemented | implemented |
| `pfnDynamicIABufferMapDiscard` | implemented | implemented |
| `pfnDynamicConstantBufferUnmap` | implemented | implemented |
| `pfnPsSetConstantBuffers` | implemented | implemented |
| `pfnIaSetInputLayout` | implemented | implemented |
| `pfnIaSetVertexBuffers` | implemented | implemented |
| `pfnIaSetIndexBuffer` | implemented | implemented |
| `pfnDrawIndexedInstanced` | implemented | implemented |
| `pfnDrawInstanced` | implemented | implemented |
| `pfnDynamicResourceMapDiscard` | implemented | implemented |
| `pfnDynamicResourceUnmap` | implemented | implemented |
| `pfnGsSetConstantBuffers` | implemented | implemented |
| `pfnGsSetShader` | implemented | implemented |
| `pfnIaSetTopology` | implemented | implemented |
| `pfnStagingResourceMap` | implemented | implemented |
| `pfnStagingResourceUnmap` | implemented | implemented |
| `pfnVsSetShaderResources` | implemented | implemented |
| `pfnVsSetSamplers` | implemented | implemented |
| `pfnGsSetShaderResources` | implemented | implemented |
| `pfnGsSetSamplers` | implemented | implemented |
| `pfnSetRenderTargets` | implemented | implemented |
| `pfnShaderResourceViewReadAfterWriteHazard` | implemented | implemented |
| `pfnResourceReadAfterWriteHazard` | implemented | implemented |
| `pfnSetBlendState` | implemented | implemented |
| `pfnSetDepthStencilState` | implemented | implemented |
| `pfnSetRasterizerState` | implemented | implemented |
| `pfnQueryEnd` | implemented | implemented |
| `pfnQueryBegin` | implemented | implemented |
| `pfnResourceCopyRegion` | implemented | implemented |
| `pfnResourceUpdateSubresourceUP` | implemented | implemented |
| `pfnSoSetTargets` | implemented | implemented |
| `pfnDrawAuto` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnSetViewports` | implemented | implemented |
| `pfnSetScissorRects` | implemented | implemented |
| `pfnClearRenderTargetView` | implemented | implemented |
| `pfnClearDepthStencilView` | implemented | implemented |
| `pfnSetPredication` | stub (refuses non-null predicate) | stub (refuses non-null predicate) |
| `pfnQueryGetData` | implemented | implemented |
| `pfnFlush` | implemented | implemented |
| `pfnGenMips` | implemented | implemented |
| `pfnResourceCopy` | implemented | implemented |
| `pfnResourceResolveSubresource` | stub (reports device removed on feature use); implemented with 4× color qualification | stub (reports device removed on feature use); implemented with 4× color qualification |
| `pfnResourceMap` | implemented | implemented |
| `pfnResourceUnmap` | implemented | implemented |
| `pfnResourceIsStagingBusy` | implemented | implemented |
| `pfnRelocateDeviceFuncs` | implemented | implemented |
| `pfnCalcPrivateResourceSize` | implemented | implemented |
| `pfnCalcPrivateOpenedResourceSize` | implemented | implemented |
| `pfnCreateResource` | implemented | implemented |
| `pfnOpenResource` | implemented | implemented |
| `pfnDestroyResource` | implemented | implemented |
| `pfnCalcPrivateShaderResourceViewSize` | implemented | implemented |
| `pfnCreateShaderResourceView` | implemented | implemented |
| `pfnDestroyShaderResourceView` | implemented | implemented |
| `pfnCalcPrivateRenderTargetViewSize` | implemented | implemented |
| `pfnCreateRenderTargetView` | implemented | implemented |
| `pfnDestroyRenderTargetView` | implemented | implemented |
| `pfnCalcPrivateDepthStencilViewSize` | implemented | implemented |
| `pfnCreateDepthStencilView` | implemented | implemented |
| `pfnDestroyDepthStencilView` | implemented | implemented |
| `pfnCalcPrivateElementLayoutSize` | implemented | implemented |
| `pfnCreateElementLayout` | implemented | implemented |
| `pfnDestroyElementLayout` | implemented | implemented |
| `pfnCalcPrivateBlendStateSize` | implemented | implemented |
| `pfnCreateBlendState` | implemented | implemented |
| `pfnDestroyBlendState` | implemented | implemented |
| `pfnCalcPrivateDepthStencilStateSize` | implemented | implemented |
| `pfnCreateDepthStencilState` | implemented | implemented |
| `pfnDestroyDepthStencilState` | implemented | implemented |
| `pfnCalcPrivateRasterizerStateSize` | implemented | implemented |
| `pfnCreateRasterizerState` | implemented | implemented |
| `pfnDestroyRasterizerState` | implemented | implemented |
| `pfnCalcPrivateShaderSize` | implemented | implemented |
| `pfnCreateVertexShader` | implemented | implemented |
| `pfnCreateGeometryShader` | implemented | implemented |
| `pfnCreatePixelShader` | implemented | implemented |
| `pfnCalcPrivateGeometryShaderWithStreamOutput` | implemented (stream zero, one output buffer) | implemented (stream zero, one output buffer) |
| `pfnCreateGeometryShaderWithStreamOutput` | implemented (stream zero, one output buffer) | implemented (stream zero, one output buffer) |
| `pfnDestroyShader` | implemented | implemented |
| `pfnCalcPrivateSamplerSize` | implemented | implemented |
| `pfnCreateSampler` | implemented | implemented |
| `pfnDestroySampler` | implemented | implemented |
| `pfnCalcPrivateQuerySize` | implemented | implemented |
| `pfnCreateQuery` | implemented | implemented |
| `pfnDestroyQuery` | implemented | implemented |
| `pfnCheckFormatSupport` | implemented | implemented |
| `pfnCheckMultisampleQualityLevels` | implemented | implemented |
| `pfnCheckCounterInfo` | implemented | implemented |
| `pfnCheckCounter` | stub (reports unsupported or invalid counter) | stub (reports unsupported or invalid counter) |
| `pfnDestroyDevice` | implemented | implemented |
| `pfnSetTextFilterSize` | stub (no-op) | stub (no-op) |
| `pfnResourceConvert` | implemented | implemented |
| `pfnResourceConvertRegion` | implemented | implemented |
| `pfnDrawIndexedInstancedIndirect` | implemented | implemented |
| `pfnDrawInstancedIndirect` | implemented | implemented |
| `pfnCommandListExecute` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnHsSetShaderResources` | implemented | implemented |
| `pfnHsSetShader` | implemented | implemented |
| `pfnHsSetSamplers` | implemented | implemented |
| `pfnHsSetConstantBuffers` | implemented | implemented |
| `pfnDsSetShaderResources` | implemented | implemented |
| `pfnDsSetShader` | implemented | implemented |
| `pfnDsSetSamplers` | implemented | implemented |
| `pfnDsSetConstantBuffers` | implemented | implemented |
| `pfnCreateHullShader` | implemented | implemented |
| `pfnCreateDomainShader` | implemented | implemented |
| `pfnCheckDeferredContextHandleSizes` | stub (zero sizes) | stub (zero sizes) |
| `pfnCalcDeferredContextHandleSize` | stub (placeholder size) | stub (placeholder size) |
| `pfnCalcPrivateDeferredContextSize` | stub (placeholder size) | stub (placeholder size) |
| `pfnCreateDeferredContext` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnAbandonCommandList` | stub (no-op) | stub (no-op) |
| `pfnCalcPrivateCommandListSize` | stub (placeholder size) | stub (placeholder size) |
| `pfnCreateCommandList` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnDestroyCommandList` | stub (no-op) | stub (no-op) |
| `pfnCalcPrivateTessellationShaderSize` | implemented | implemented |
| `pfnPsSetShaderWithIfaces` | implemented for zero class instances | implemented for zero class instances |
| `pfnVsSetShaderWithIfaces` | implemented for zero class instances | implemented for zero class instances |
| `pfnGsSetShaderWithIfaces` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnHsSetShaderWithIfaces` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnDsSetShaderWithIfaces` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnCsSetShaderWithIfaces` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnCreateComputeShader` | implemented on d3d11-compute, stub on d3d11-ddi | implemented on d3d11-compute, stub on d3d11-ddi |
| `pfnCsSetShader` | implemented on d3d11-compute, stub on d3d11-ddi | implemented on d3d11-compute, stub on d3d11-ddi |
| `pfnCsSetShaderResources` | implemented (compute binding state) | implemented (compute binding state) |
| `pfnCsSetSamplers` | implemented (compute binding state) | implemented (compute binding state) |
| `pfnCsSetConstantBuffers` | implemented (compute binding state) | implemented (compute binding state) |
| `pfnCalcPrivateUnorderedAccessViewSize` | implemented | implemented |
| `pfnCreateUnorderedAccessView` | implemented | implemented |
| `pfnDestroyUnorderedAccessView` | implemented | implemented |
| `pfnClearUnorderedAccessViewUint` | implemented | implemented |
| `pfnClearUnorderedAccessViewFloat` | implemented | implemented |
| `pfnCsSetUnorderedAccessViews` | implemented on d3d11-compute, stub on d3d11-ddi | implemented on d3d11-compute, stub on d3d11-ddi |
| `pfnDispatch` | implemented on d3d11-compute, stub on d3d11-ddi | implemented on d3d11-compute, stub on d3d11-ddi |
| `pfnDispatchIndirect` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnSetResourceMinLOD` | implemented | implemented |
| `pfnCopyStructureCount` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnRecycleCommandList` | stub (no-op) | stub (no-op) |
| `pfnRecycleCreateCommandList` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnRecycleCreateDeferredContext` | stub (reports device removed on feature use) | stub (reports device removed on feature use) |
| `pfnRecycleDestroyCommandList` | stub (no-op) | stub (no-op) |
| `pfnDiscard` | outside ABI | implemented (discard hint) |
| `pfnAssignDebugBinary` | outside ABI | no-op, capability off |
| `pfnDynamicConstantBufferMapNoOverwrite` | outside ABI | generic map callback, optional cap off |
| `pfnCheckDirectFlipSupport` | outside ABI | implemented (reports false) |
| `pfnClearView` | outside ABI | implemented for full render-target views |

## Workload priority

These are estimates based on where each operation enters a frame. There is no DWM or application call-count trace for this tree. Desktop duplication delivers a BGRA8 DXGI surface with dirty and move rectangles. Resource copies, staging maps and synchronization are the direct dependencies. An MSAA resolve matters upstream when capturing a game's render target. Compute processing and geometry shaders depend on the application. [Microsoft desktop duplication API](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/desktop-dup-api)

The table ranks the baseline gaps by expected workload relevance. Names omit the common `pfn` prefix. Within a tier, size, creation and binding operations generally travel together.

| Priority | Baseline stub or refusal | Likely consumer and implementation status |
|---|---|---|
| 1 | ResourceResolveSubresource | Capture of multisampled game frames. The qualified path now also resolves UNORM samples into single-level tiled render targets. |
| 2 | CsSetShaderResources, CsSetConstantBuffers, CsSetSamplers | Compute postprocessing and color conversion. Slot bindings and unbinds now use the device's compute-stage state and lifetime handling. |
| 2 | CreateComputeShader, CsSetShader, CsSetUnorderedAccessViews, Dispatch | The execution side of those workloads. The d3d11-compute profile translates a scalar DWORD kernel to SPIR-V, compiles for SM89 and dispatches isolated general-compute command 47. The shader accepts a single stride-four structured UAV and x-indexed stores. |
| 3 | CalcPrivateGeometryShaderWithStreamOutput, CreateGeometryShaderWithStreamOutput, DrawAuto | Games using geometry expansion or particle streams. The size and creation callbacks now accept supported geometry shaders with stream zero, one buffer and rasterized stream zero. Draws with capture buffers bound and DrawAuto still require output emission and a GPU-produced count. |
| 3 | SetPredication, DispatchIndirect, CopyStructureCount | Conditional rendering and GPU-driven work. These require predicate results, indirect execution or UAV counters. |
| 4 | VsSetShaderWithIfaces, PsSetShaderWithIfaces, GsSetShaderWithIfaces, HsSetShaderWithIfaces, DsSetShaderWithIfaces, CsSetShaderWithIfaces | Applications using shader class linkage. Ordinary shader setters have separate callbacks. |
| 5 | CheckDeferredContextHandleSizes, CalcDeferredContextHandleSize, CalcPrivateDeferredContextSize, CreateDeferredContext, AbandonCommandList, CalcPrivateCommandListSize, CreateCommandList, CommandListExecute, DestroyCommandList, RecycleCommandList, RecycleCreateCommandList, RecycleCreateDeferredContext, RecycleDestroyCommandList | The adapter reports no native threading caps, so the runtime can emulate deferred work before the driver sees it. |
| 6 | CheckCounter, SetTextFilterSize | Optional performance counters and legacy text filtering. The adapter advertises zero hardware counters. |

GenMips, OpenResource, UpdateSubresource, dynamic buffer map/unmap, instanced draws and independent-target blend selection already have code paths. The query implementation handles event completion. Occlusion and timestamps need GPU-generated results. Read-only DSV flags require enforcing per-aspect protection in draw and clear. The presence of OpenResource alone does not establish NT-handle interoperability.

## D3D11.1 interface

The hardware 11.1 table has 155 slots. Its five additions are Discard, AssignDebugBinary, DynamicConstantBufferMapNoOverwrite, CheckDirectFlipSupport and ClearView. Several inherited slots change ABI. For example, constant-buffer setters gain ranges, copy and update operations gain flags, and shader creation takes revised signatures. Blend and rasterizer creation use revised descriptors. Flush and relocation also change signature.

The driver forwards complete constant-buffer ranges, copy/update flags and compatible shader and state descriptors through typed adapters. Partial constant-buffer ranges, logic operations and forced sampling are unsupported. Caps for optional debug binaries, minimum precision and logic operations are zero. The public 11.1 DDI probe prints feature level and the actual interface recorded at successful UMD device creation.
