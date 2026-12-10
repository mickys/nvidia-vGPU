# D3D11 device DDI inventory

Slots follow the Windows 10.0.26100 d3d10umddi.h hardware ABI (D3D10PSGP disabled). The 11.0 column follows osvgpu_init_11_table with OSVGPU_INTERNAL_D3D11_DDI enabled. Implemented means the callback handles a supported case. Feature, format and resource restrictions still apply. The adapter rejects the 11.1 interface before it writes a device table.

| Device callback | D3D11.0 | D3D11.1 |
|---|---|---|
| `pfnDefaultConstantBufferUpdateSubresourceUP` | implemented | missing |
| `pfnVsSetConstantBuffers` | implemented | missing |
| `pfnPsSetShaderResources` | implemented | missing |
| `pfnPsSetShader` | implemented | missing |
| `pfnPsSetSamplers` | implemented | missing |
| `pfnVsSetShader` | implemented | missing |
| `pfnDrawIndexed` | implemented | missing |
| `pfnDraw` | implemented | missing |
| `pfnDynamicIABufferMapNoOverwrite` | implemented | missing |
| `pfnDynamicIABufferUnmap` | implemented | missing |
| `pfnDynamicConstantBufferMapDiscard` | implemented | missing |
| `pfnDynamicIABufferMapDiscard` | implemented | missing |
| `pfnDynamicConstantBufferUnmap` | implemented | missing |
| `pfnPsSetConstantBuffers` | implemented | missing |
| `pfnIaSetInputLayout` | implemented | missing |
| `pfnIaSetVertexBuffers` | implemented | missing |
| `pfnIaSetIndexBuffer` | implemented | missing |
| `pfnDrawIndexedInstanced` | implemented | missing |
| `pfnDrawInstanced` | implemented | missing |
| `pfnDynamicResourceMapDiscard` | implemented | missing |
| `pfnDynamicResourceUnmap` | implemented | missing |
| `pfnGsSetConstantBuffers` | implemented | missing |
| `pfnGsSetShader` | implemented | missing |
| `pfnIaSetTopology` | implemented | missing |
| `pfnStagingResourceMap` | implemented | missing |
| `pfnStagingResourceUnmap` | implemented | missing |
| `pfnVsSetShaderResources` | implemented | missing |
| `pfnVsSetSamplers` | implemented | missing |
| `pfnGsSetShaderResources` | implemented | missing |
| `pfnGsSetSamplers` | implemented | missing |
| `pfnSetRenderTargets` | implemented | missing |
| `pfnShaderResourceViewReadAfterWriteHazard` | implemented | missing |
| `pfnResourceReadAfterWriteHazard` | implemented | missing |
| `pfnSetBlendState` | implemented | missing |
| `pfnSetDepthStencilState` | implemented | missing |
| `pfnSetRasterizerState` | implemented | missing |
| `pfnQueryEnd` | implemented | missing |
| `pfnQueryBegin` | implemented | missing |
| `pfnResourceCopyRegion` | implemented | missing |
| `pfnResourceUpdateSubresourceUP` | implemented | missing |
| `pfnSoSetTargets` | implemented | missing |
| `pfnDrawAuto` | stub (reports device removed on feature use) | missing |
| `pfnSetViewports` | implemented | missing |
| `pfnSetScissorRects` | implemented | missing |
| `pfnClearRenderTargetView` | implemented | missing |
| `pfnClearDepthStencilView` | implemented | missing |
| `pfnSetPredication` | stub (refuses non-null predicate) | missing |
| `pfnQueryGetData` | implemented | missing |
| `pfnFlush` | implemented | missing |
| `pfnGenMips` | implemented | missing |
| `pfnResourceCopy` | implemented | missing |
| `pfnResourceResolveSubresource` | stub (reports device removed on feature use); implemented with 4× color qualification | missing |
| `pfnResourceMap` | implemented | missing |
| `pfnResourceUnmap` | implemented | missing |
| `pfnResourceIsStagingBusy` | implemented | missing |
| `pfnRelocateDeviceFuncs` | implemented | missing |
| `pfnCalcPrivateResourceSize` | implemented | missing |
| `pfnCalcPrivateOpenedResourceSize` | implemented | missing |
| `pfnCreateResource` | implemented | missing |
| `pfnOpenResource` | implemented | missing |
| `pfnDestroyResource` | implemented | missing |
| `pfnCalcPrivateShaderResourceViewSize` | implemented | missing |
| `pfnCreateShaderResourceView` | implemented | missing |
| `pfnDestroyShaderResourceView` | implemented | missing |
| `pfnCalcPrivateRenderTargetViewSize` | implemented | missing |
| `pfnCreateRenderTargetView` | implemented | missing |
| `pfnDestroyRenderTargetView` | implemented | missing |
| `pfnCalcPrivateDepthStencilViewSize` | implemented | missing |
| `pfnCreateDepthStencilView` | implemented | missing |
| `pfnDestroyDepthStencilView` | implemented | missing |
| `pfnCalcPrivateElementLayoutSize` | implemented | missing |
| `pfnCreateElementLayout` | implemented | missing |
| `pfnDestroyElementLayout` | implemented | missing |
| `pfnCalcPrivateBlendStateSize` | implemented | missing |
| `pfnCreateBlendState` | implemented | missing |
| `pfnDestroyBlendState` | implemented | missing |
| `pfnCalcPrivateDepthStencilStateSize` | implemented | missing |
| `pfnCreateDepthStencilState` | implemented | missing |
| `pfnDestroyDepthStencilState` | implemented | missing |
| `pfnCalcPrivateRasterizerStateSize` | implemented | missing |
| `pfnCreateRasterizerState` | implemented | missing |
| `pfnDestroyRasterizerState` | implemented | missing |
| `pfnCalcPrivateShaderSize` | implemented | missing |
| `pfnCreateVertexShader` | implemented | missing |
| `pfnCreateGeometryShader` | implemented | missing |
| `pfnCreatePixelShader` | implemented | missing |
| `pfnCalcPrivateGeometryShaderWithStreamOutput` | stub (placeholder size) | missing |
| `pfnCreateGeometryShaderWithStreamOutput` | stub (reports device removed on feature use) | missing |
| `pfnDestroyShader` | implemented | missing |
| `pfnCalcPrivateSamplerSize` | implemented | missing |
| `pfnCreateSampler` | implemented | missing |
| `pfnDestroySampler` | implemented | missing |
| `pfnCalcPrivateQuerySize` | implemented | missing |
| `pfnCreateQuery` | implemented | missing |
| `pfnDestroyQuery` | implemented | missing |
| `pfnCheckFormatSupport` | implemented | missing |
| `pfnCheckMultisampleQualityLevels` | implemented | missing |
| `pfnCheckCounterInfo` | implemented | missing |
| `pfnCheckCounter` | stub (reports unsupported or invalid counter) | missing |
| `pfnDestroyDevice` | implemented | missing |
| `pfnSetTextFilterSize` | stub (no-op) | missing |
| `pfnResourceConvert` | implemented | missing |
| `pfnResourceConvertRegion` | implemented | missing |
| `pfnDrawIndexedInstancedIndirect` | implemented | missing |
| `pfnDrawInstancedIndirect` | implemented | missing |
| `pfnCommandListExecute` | stub (reports device removed on feature use) | missing |
| `pfnHsSetShaderResources` | implemented | missing |
| `pfnHsSetShader` | implemented | missing |
| `pfnHsSetSamplers` | implemented | missing |
| `pfnHsSetConstantBuffers` | implemented | missing |
| `pfnDsSetShaderResources` | implemented | missing |
| `pfnDsSetShader` | implemented | missing |
| `pfnDsSetSamplers` | implemented | missing |
| `pfnDsSetConstantBuffers` | implemented | missing |
| `pfnCreateHullShader` | implemented | missing |
| `pfnCreateDomainShader` | implemented | missing |
| `pfnCheckDeferredContextHandleSizes` | stub (zero sizes) | missing |
| `pfnCalcDeferredContextHandleSize` | stub (placeholder size) | missing |
| `pfnCalcPrivateDeferredContextSize` | stub (placeholder size) | missing |
| `pfnCreateDeferredContext` | stub (reports device removed on feature use) | missing |
| `pfnAbandonCommandList` | stub (no-op) | missing |
| `pfnCalcPrivateCommandListSize` | stub (placeholder size) | missing |
| `pfnCreateCommandList` | stub (reports device removed on feature use) | missing |
| `pfnDestroyCommandList` | stub (no-op) | missing |
| `pfnCalcPrivateTessellationShaderSize` | implemented | missing |
| `pfnPsSetShaderWithIfaces` | stub (reports device removed on feature use) | missing |
| `pfnVsSetShaderWithIfaces` | stub (reports device removed on feature use) | missing |
| `pfnGsSetShaderWithIfaces` | stub (reports device removed on feature use) | missing |
| `pfnHsSetShaderWithIfaces` | stub (reports device removed on feature use) | missing |
| `pfnDsSetShaderWithIfaces` | stub (reports device removed on feature use) | missing |
| `pfnCsSetShaderWithIfaces` | stub (reports device removed on feature use) | missing |
| `pfnCreateComputeShader` | stub (reports device removed on feature use) | missing |
| `pfnCsSetShader` | stub (reports device removed on feature use); implemented with compute preparation qualification | missing |
| `pfnCsSetShaderResources` | stub (reports device removed on feature use) | missing |
| `pfnCsSetSamplers` | stub (reports device removed on feature use) | missing |
| `pfnCsSetConstantBuffers` | stub (reports device removed on feature use) | missing |
| `pfnCalcPrivateUnorderedAccessViewSize` | implemented | missing |
| `pfnCreateUnorderedAccessView` | implemented | missing |
| `pfnDestroyUnorderedAccessView` | implemented | missing |
| `pfnClearUnorderedAccessViewUint` | implemented | missing |
| `pfnClearUnorderedAccessViewFloat` | implemented | missing |
| `pfnCsSetUnorderedAccessViews` | stub (reports device removed on feature use); implemented with compute preparation qualification | missing |
| `pfnDispatch` | stub (reports device removed on feature use); implemented with compute preparation qualification | missing |
| `pfnDispatchIndirect` | stub (reports device removed on feature use) | missing |
| `pfnSetResourceMinLOD` | implemented | missing |
| `pfnCopyStructureCount` | stub (reports device removed on feature use) | missing |
| `pfnRecycleCommandList` | stub (no-op) | missing |
| `pfnRecycleCreateCommandList` | stub (reports device removed on feature use) | missing |
| `pfnRecycleCreateDeferredContext` | stub (reports device removed on feature use) | missing |
| `pfnRecycleDestroyCommandList` | stub (no-op) | missing |
| `pfnDiscard` | outside ABI | missing |
| `pfnAssignDebugBinary` | outside ABI | missing |
| `pfnDynamicConstantBufferMapNoOverwrite` | outside ABI | missing |
| `pfnCheckDirectFlipSupport` | outside ABI | missing |
| `pfnClearView` | outside ABI | missing |
