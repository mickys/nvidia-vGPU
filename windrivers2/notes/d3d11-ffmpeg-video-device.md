# FFmpeg desktop duplication and device creation

The supplied c02 dda.log ends in D3D11CreateDevice with 0x887a0004 before FFmpeg enumerates the output. The log does not identify the failing runtime check or FFmpeg revision. Upstream ddagrab passes null device and options to av_hwdevice_ctx_create. This selects the default hardware adapter, null software module, VIDEO_SUPPORT alone, a null feature-level array with count zero, D3D11_SDK_VERSION, and null feature-level and immediate-context outputs. Explicit adapter selection uses UNKNOWN with the selected adapter. Debug adds DEBUG only when requested. The regression probe reads the negotiated level from the returned device and checks the actual adapter. [FFmpeg device creation](https://github.com/FFmpeg/FFmpeg/blob/master/libavutil/hwcontext_d3d11va.c) and [ddagrab](https://github.com/FFmpeg/FFmpeg/blob/master/libavfilter/vsrc_ddagrab.c).

Microsoft describes WDDM 1.2 as the video-support boundary above feature level 9.x. A null feature-level list starts at 11_0. DDI version, feature level and decoder profile count are independent. With the D3D11.1 DDI the runtime requests subobject ID 2, using D3D11_1DDI_VIDEO_INPUT and D3D11_1DDI_VIDEODEVICEFUNCS. Decoder, processor and protection capabilities are discovered through that table. [Device flag](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_create_device_flag), [device creation](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-d3d11createdevice), [RetrieveSubObject](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_retrievesubobject) and [video table](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/ns-d3d10umddi-d3d11_1ddi_videodevicefuncs).

The miniport reports WDDM 2.9. The round 3 D3D11.1 implementation answers ID 2, exposes zero decoder profiles and configs, and provides a stateless processor enumerator with zero formats and rate-conversion caps. It advertises no crypto or accelerator objects. A typed callback exists for every slot. The default profile still disables the D3D11 table. The capture manifests use the dedicated d3d11-ddi profile. The optional NVUMD DDI trial redirects them to nvumd-discover.

## After creation

1. Query ID3D11VideoDevice and query the immediate context for ID3D11VideoContext, then obtain the device's DXGI adapter and enumerate the requested attached output (default index zero).
2. Pass the same device to IDXGIOutput5::DuplicateOutput1 when available or IDXGIOutput1::DuplicateOutput on the legacy path.
3. Acquire a frame as a texture, handle timeouts, and release the frame before acquiring the next.
4. Support B8G8R8A8_UNORM frame copies and render-target operations for the default mouse overlay.
5. For the logged hwdownload command, copy to staging, map for reading and honor RowPitch before software conversion. [FFmpeg capture](https://github.com/FFmpeg/FFmpeg/blob/master/libavfilter/vsrc_ddagrab.c) and [D3D11VA transfer](https://github.com/FFmpeg/FFmpeg/blob/master/libavutil/hwcontext_d3d11va.c).

## Package and guest evidence

| Driver feature | Profiles |
|---|---|
| D3D11 applications at FL 10_x through the 10.0/10.1 DDI, including BGRA render targets, copies, staging maps and shared-resource opens | default and both NVUMD profiles |
| 11.0 and 11.1 device tables, including the 11.1 video subobject with zero decoder profiles | d3d11-ddi, d3d11-ddi-trace, d3d11-compute, and both NVUMD profiles only with the optional DDI trial |
| Public compute dispatch for the bounded uint-buffer shader | d3d11-compute only. COMPUTE_BIND in the NVUMD profiles selects a separate path. |

1. On c04, adapter 0 was OSVGPU (10de:26b1) with an attached 1280×800 desktop at 60 Hz. Windows reported composition enabled and HDR unsupported.
2. DxDiag reported DDI version 12 and driver model WDDM 2.9. The KMT query independently returned WDDM 2900.
3. DxDiag listed feature levels 11_0, 10_1, 10_0, 9_3, 9_2, 9_1 and 1_0_CORE.
4. The D3D11 hardware probe negotiated 10_1. Explicit requests for 11_0, 11_1, 12_0 and 12_1 returned 0x887a0004. ExtendedResourceSharing and SharedResourceTier were both zero.
5. The recorded nvumd-discover switch set omitted OSVGPU_INTERNAL_D3D11_DDI. The c04 output does not record DWM's selected feature level. Earlier opt-in runs recorded DWM restarts and a black desktop during resource creation with the 11.0 table. [Historical DWM observations](d3d11-fl11-survey-20261201.md)

## Duplication and sharing

Sunshine's RAM backend offers BGRA8 and BGRX8. Its VRAM backend also offers RGBA16F and RGBA8. DXGI selects the frame format on the output's adapter. The driver needs working same-format copies and staging reads for the RAM path. The current SDR guest cannot establish HDR output support. Sunshine retries an available but failing DuplicateOutput1. The FFmpeg-arguments probe explicitly exercises legacy fallback on failure and records both HRESULTs when that happens. [Microsoft DuplicateOutput1](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_5/nf-dxgi1_5-idxgioutput5-duplicateoutput1)

For Sunshine's GPU path the producer creates a default, single-mip, single-slice SRV/RTV texture. DXGI manages handle access rights and keyed ownership. The UMD submits pending work at ResolveSharedResource and reconstructs the texture from allocation metadata at OpenResource. The miniport supplies section backing that both devices can access. The probes open a read-only NT handle on a second device and then in a child process, acquire the key and sample into a private BGRA target for exact readback. BGRA8 and RGBA16F of this shape are in the baseline shared texture list. [Shared textures](https://learn.microsoft.com/en-us/windows/win32/direct3d11/direct3d-11-1-features#extended-support-for-shared-texture2d-resources), [CreateSharedHandle](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgiresource1-createsharedhandle), [OpenSharedResource1](https://learn.microsoft.com/en-us/windows/win32/api/d3d11_1/nf-d3d11_1-id3d11device1-opensharedresource1)
