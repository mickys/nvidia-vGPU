# D3D10 device callback inventory

OpenAdapter10 publishes CalcPrivateDeviceSize, CreateDevice and CloseAdapter. The size callback returns sizeof(osvgpu_umd_device). After creating the context and paging queue, CreateDevice fills the 10.0 table. For 10.1 it builds a common prefix and installs version-specific relocation, view, blend and conversion callbacks. The default Make configuration enables the experimental 10.1 path.

The quad needs a vertex layout and buffer, VS and PS, an SRV and sampler, an RTV, viewport, topology and Draw. Each already has a callback. The probe additionally exercises ClearRenderTargetView, ResourceCopy and staging Map/Unmap.

Implemented indicates an assigned handler with bounded semantics. For example, stream-output binding retains targets, counters report unsupported, and 10.1 conversion uses the copy handler's supported format pairs. Hardware execution is a separate check. Rows follow the project's WDK ABI fixture. Callback names omit the osvgpu_ prefix.

Card 616 promotes three callbacks to the default profile. The host mock checks the declaration, exact 48-byte ordered capture, retained vertex count and overflow for an identity SM4 vertex shader and a pass-through geometry shader. General native GS draws still require the geometry profile. SetPredication accepts issued SO overflow predicates and counted occlusion predicates on capable miniports. SetTextFilterSize retains the 1–7 texel width and height with initial values of one. Text-filter sampler execution is unsupported.

With the qualified 4× resolve callback the inventory has 101 implemented / 0 stub / 0 missing at 10.0 and 103 / 0 / 0 at 10.1. On a device without the 4× capability, the runtime receives 100 and 102 populated slots respectively. The one optional null slot is pfnResourceResolveSubresource.

The alpha-coverage profile admits RGBA8 4× on matched miniports. Event queries use a completion event. When the miniport advertises counted draws (the d3d9-hal profile), occlusion queries accumulate GPU sample reports for basic and textured non-indexed draws. Indexed, MRT and geometry packets have no counted wrapper.

| Device slot | D3D10 | D3D10.1 |
|---|---|---|
| pfnDefaultConstantBufferUpdateSubresourceUP | Implemented · update_buffer | Implemented · update_buffer |
| pfnVsSetConstantBuffers | Implemented · vs_cbufs | Implemented · vs_cbufs |
| pfnPsSetShaderResources | Implemented · set_resources | Implemented · set_resources |
| pfnPsSetShader | Implemented · bind_ps | Implemented · bind_ps |
| pfnPsSetSamplers | Implemented · set_samplers | Implemented · set_samplers |
| pfnVsSetShader | Implemented · bind_vs | Implemented · bind_vs |
| pfnDrawIndexed | Implemented · draw_indexed | Implemented · draw_indexed |
| pfnDraw | Implemented · draw | Implemented · draw |
| pfnDynamicIABufferMapNoOverwrite | Implemented · resource_map | Implemented · resource_map |
| pfnDynamicIABufferUnmap | Implemented · resource_unmap | Implemented · resource_unmap |
| pfnDynamicConstantBufferMapDiscard | Implemented · resource_map | Implemented · resource_map |
| pfnDynamicIABufferMapDiscard | Implemented · resource_map | Implemented · resource_map |
| pfnDynamicConstantBufferUnmap | Implemented · resource_unmap | Implemented · resource_unmap |
| pfnPsSetConstantBuffers | Implemented · ps_cbufs | Implemented · ps_cbufs |
| pfnIaSetInputLayout | Implemented · bind_layout | Implemented · bind_layout |
| pfnIaSetVertexBuffers | Implemented · vertex_buffers | Implemented · vertex_buffers |
| pfnIaSetIndexBuffer | Implemented · index_buffer | Implemented · index_buffer |
| pfnDrawIndexedInstanced | Implemented · draw_indexed_instanced | Implemented · draw_indexed_instanced |
| pfnDrawInstanced | Implemented · draw_instanced | Implemented · draw_instanced |
| pfnDynamicResourceMapDiscard | Implemented · dynamic_resource_map_discard | Implemented · dynamic_resource_map_discard |
| pfnDynamicResourceUnmap | Implemented · dynamic_resource_unmap | Implemented · dynamic_resource_unmap |
| pfnGsSetConstantBuffers | Implemented · gs_cbufs | Implemented · gs_cbufs |
| pfnGsSetShader | Implemented · bind_gs | Implemented · bind_gs |
| pfnIaSetTopology | Implemented · topology | Implemented · topology |
| pfnStagingResourceMap | Implemented · resource_map | Implemented · resource_map |
| pfnStagingResourceUnmap | Implemented · resource_unmap | Implemented · resource_unmap |
| pfnVsSetShaderResources | Implemented · vs_resources | Implemented · vs_resources |
| pfnVsSetSamplers | Implemented · vs_samplers | Implemented · vs_samplers |
| pfnGsSetShaderResources | Implemented · gs_resources | Implemented · gs_resources |
| pfnGsSetSamplers | Implemented · gs_samplers | Implemented · gs_samplers |
| pfnSetRenderTargets | Implemented · set_render_targets | Implemented · set_render_targets |
| pfnShaderResourceViewReadAfterWriteHazard | Implemented · srv_read_after_write | Implemented · srv_read_after_write |
| pfnResourceReadAfterWriteHazard | Implemented · resource_read_after_write | Implemented · resource_read_after_write |
| pfnSetBlendState | Implemented · set_blend_state | Implemented · set_blend_state |
| pfnSetDepthStencilState | Implemented · set_depth_state | Implemented · set_depth_state |
| pfnSetRasterizerState | Implemented · set_rasterizer_state | Implemented · set_rasterizer_state |
| pfnQueryEnd | Implemented · query_end | Implemented · query_end |
| pfnQueryBegin | Implemented · query_begin | Implemented · query_begin |
| pfnResourceCopyRegion | Implemented · copy_region | Implemented · copy_region |
| pfnResourceUpdateSubresourceUP | Implemented · update_buffer | Implemented · update_buffer |
| pfnSoSetTargets | Implemented · so_targets | Implemented · so_targets |
| pfnDrawAuto | Implemented · draw_auto_10 | Implemented · draw_auto_10 |
| pfnSetViewports | Implemented · viewports | Implemented · viewports |
| pfnSetScissorRects | Implemented · scissors | Implemented · scissors |
| pfnClearRenderTargetView | Implemented · clear_rtv | Implemented · clear_rtv |
| pfnClearDepthStencilView | Implemented · clear_dsv | Implemented · clear_dsv |
| pfnSetPredication | Implemented · set_predication | Implemented · set_predication |
| pfnQueryGetData | Implemented · query_get_data | Implemented · query_get_data |
| pfnFlush | Implemented · flush | Implemented · flush |
| pfnGenMips | Implemented · gen_mips | Implemented · gen_mips |
| pfnResourceCopy | Implemented · copy_resource | Implemented · copy_resource |
| pfnResourceResolveSubresource | Implemented on 4×-qualified devices | Implemented on 4×-qualified devices |
| pfnResourceMap | Implemented · resource_map | Implemented · resource_map |
| pfnResourceUnmap | Implemented · resource_unmap | Implemented · resource_unmap |
| pfnResourceIsStagingBusy | Implemented · resource_is_staging_busy | Implemented · resource_is_staging_busy |
| pfnRelocateDeviceFuncs | Implemented · relocate_device_funcs | Implemented · relocate_10_1 |
| pfnCalcPrivateResourceSize | Implemented · calc_private_resource_size | Implemented · calc_private_resource_size |
| pfnCalcPrivateOpenedResourceSize | Implemented · calc_private_opened_resource_size | Implemented · calc_private_opened_resource_size |
| pfnCreateResource | Implemented · create_resource | Implemented · create_resource |
| pfnOpenResource | Implemented · open_resource | Implemented · open_resource |
| pfnDestroyResource | Implemented · destroy_resource | Implemented · destroy_resource |
| pfnCalcPrivateShaderResourceViewSize | Implemented · calc_srv | Implemented · calc_srv_10_1 |
| pfnCreateShaderResourceView | Implemented · create_srv | Implemented · create_srv_10_1 |
| pfnDestroyShaderResourceView | Implemented · destroy_srv | Implemented · destroy_srv |
| pfnCalcPrivateRenderTargetViewSize | Implemented · calc_private_rtv_size | Implemented · calc_private_rtv_size |
| pfnCreateRenderTargetView | Implemented · create_rtv | Implemented · create_rtv |
| pfnDestroyRenderTargetView | Implemented · destroy_rtv | Implemented · destroy_rtv |
| pfnCalcPrivateDepthStencilViewSize | Implemented · calc_dsv | Implemented · calc_dsv |
| pfnCreateDepthStencilView | Implemented · create_dsv | Implemented · create_dsv |
| pfnDestroyDepthStencilView | Implemented · destroy_dsv | Implemented · destroy_dsv |
| pfnCalcPrivateElementLayoutSize | Implemented · calc_layout | Implemented · calc_layout |
| pfnCreateElementLayout | Implemented · create_layout | Implemented · create_layout |
| pfnDestroyElementLayout | Implemented · destroy_layout | Implemented · destroy_layout |
| pfnCalcPrivateBlendStateSize | Implemented · calc_private_blend_state_size | Implemented · calc_private_blend_10_1_state_size |
| pfnCreateBlendState | Implemented · create_blend_state | Implemented · create_blend_10_1_state |
| pfnDestroyBlendState | Implemented · destroy_blend_10_1_state | Implemented · destroy_blend_10_1_state |
| pfnCalcPrivateDepthStencilStateSize | Implemented · calc_private_depth_state_size | Implemented · calc_private_depth_state_size |
| pfnCreateDepthStencilState | Implemented · create_depth_state | Implemented · create_depth_state |
| pfnDestroyDepthStencilState | Implemented · destroy_depth_state | Implemented · destroy_depth_state |
| pfnCalcPrivateRasterizerStateSize | Implemented · calc_private_rasterizer_state_size | Implemented · calc_private_rasterizer_state_size |
| pfnCreateRasterizerState | Implemented · create_rasterizer_state | Implemented · create_rasterizer_state |
| pfnDestroyRasterizerState | Implemented · destroy_rasterizer_state | Implemented · destroy_rasterizer_state |
| pfnCalcPrivateShaderSize | Implemented · calc_shader_size | Implemented · calc_shader_size |
| pfnCreateVertexShader | Implemented · create_vs | Implemented · create_vs |
| pfnCreateGeometryShader | Implemented · create_gs | Implemented · create_gs |
| pfnCreatePixelShader | Implemented · create_ps | Implemented · create_ps |
| pfnCalcPrivateGeometryShaderWithStreamOutput | Implemented · calc_gs_so_10 | Implemented · calc_gs_so_10 |
| pfnCreateGeometryShaderWithStreamOutput | Implemented · create_gs_so_10 | Implemented · create_gs_so_10 |
| pfnDestroyShader | Implemented · destroy_shader | Implemented · destroy_shader |
| pfnCalcPrivateSamplerSize | Implemented · calc_private_sampler_size | Implemented · calc_private_sampler_size |
| pfnCreateSampler | Implemented · create_sampler | Implemented · create_sampler |
| pfnDestroySampler | Implemented · destroy_sampler | Implemented · destroy_sampler |
| pfnCalcPrivateQuerySize | Implemented · calc_private_query_size | Implemented · calc_private_query_size |
| pfnCreateQuery | Implemented · create_query | Implemented · create_query |
| pfnDestroyQuery | Implemented · destroy_query | Implemented · destroy_query |
| pfnCheckFormatSupport | Implemented · check_format_support | Implemented · check_format_support |
| pfnCheckMultisampleQualityLevels | Implemented · check_multisample | Implemented · check_multisample |
| pfnCheckCounterInfo | Implemented · check_counter_info | Implemented · check_counter_info |
| pfnCheckCounter | Implemented · check_counter | Implemented · check_counter |
| pfnDestroyDevice | Implemented · destroy_device | Implemented · destroy_device |
| pfnSetTextFilterSize | Implemented · set_text_filter_size | Implemented · set_text_filter_size |
| pfnResourceConvert | Outside ABI | Implemented · copy_resource |
| pfnResourceConvertRegion | Outside ABI | Implemented · copy_region |
