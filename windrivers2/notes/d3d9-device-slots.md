# WDDM 2.0 D3D9 HAL device callbacks

The HAL profile reports WDDM 2.0. Legacy replacement pairs follow the runtime constraints in d3d9-hal-caps.md. AcquireResource and ReleaseResource belong to a newer negotiated interface. Implemented entries can support a subset of inputs.

The experimental shader-frame profile advertises PS 3.0. Straight-line SM2/3 instructions, conditional blocks, repeats and forward subroutine calls go through the Windows system HLSL compiler and the driver's SM4 program builder. The fixed-function hardware-vertex-processing path generates shaders for world, view and projection transforms, vertex colour, one directional light and stage-zero modulation. Its probe explicitly requests hardware vertex processing. [Shader calls](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/call---vs) · [Camera-space transformations](https://learn.microsoft.com/en-us/windows/win32/direct3d9/camera-space-transformations) · [Diffuse lighting](https://learn.microsoft.com/en-us/windows/win32/direct3d9/diffuse-lighting)

Pixel samplers 0–7 accept 2D textures and BGRA/BGRX cubes. Mipmapped cubes use power-of-two faces stored face-by-face within each atlas level. Multiple colour targets must be consecutive and share dimensions. A depth-tested MRT draw copies each colour target to tiled backing, executes one draw and copies the colours back. An active occlusion query counts the draw once. DepthFill handles a full D24S8 surface. GenerateMipSubLevels uses point or linear blits for 2D BGRA/BGRX textures. Native pixel results are pending. [Multiple render targets](https://learn.microsoft.com/en-us/windows/win32/direct3d9/multiple-render-targets)

Shader sizes come from the runtime in bytes. Constant writes use a register index and a count of four-component vectors. [CreateVertexShaderFunc](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_createvertexshaderfunc) · [CreatePixelShader](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_createpixelshader) · [SetVertexShaderConst](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_setvertexshaderconst) · [SetPixelShaderConst](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_setpixelshaderconst)

| Slot | Before | After |
|---|---|---|
| pfnSetRenderState | implemented | implemented |
| pfnUpdateWInfo | stub | stub |
| pfnValidateDevice | NULL | stub |
| pfnSetTextureStageState | implemented | implemented |
| pfnSetTexture | implemented | implemented |
| pfnSetPixelShader | NULL | implemented |
| pfnSetPixelShaderConst | NULL | implemented |
| pfnSetStreamSourceUm | implemented | implemented |
| pfnSetIndices | NULL | implemented |
| pfnSetIndicesUm | NULL | implemented |
| pfnDrawPrimitive | implemented | implemented |
| pfnDrawIndexedPrimitive | NULL | implemented |
| pfnDrawRectPatch | NULL | stub |
| pfnDrawTriPatch | NULL | stub |
| pfnDrawPrimitive2 | implemented | implemented |
| pfnDrawIndexedPrimitive2 | implemented | implemented |
| pfnVolBlt | NULL | NULL |
| pfnBufBlt | NULL | NULL |
| pfnTexBlt | NULL | NULL |
| pfnStateSet | NULL | implemented |
| pfnSetPriority | NULL | stub |
| pfnClear | implemented | implemented |
| pfnUpdatePalette | NULL | stub |
| pfnSetPalette | NULL | stub |
| pfnSetVertexShaderConst | NULL | implemented |
| pfnMultiplyTransform | NULL | implemented |
| pfnSetTransform | NULL | implemented |
| pfnSetViewport | implemented | implemented |
| pfnSetZRange | NULL | implemented |
| pfnSetMaterial | NULL | implemented |
| pfnSetLight | NULL | implemented |
| pfnCreateLight | NULL | implemented |
| pfnDestroyLight | NULL | implemented |
| pfnSetClipPlane | NULL | stub |
| pfnGetInfo | NULL | stub |
| pfnLock | implemented | implemented |
| pfnUnlock | implemented | implemented |
| pfnCreateResource | NULL | NULL |
| pfnDestroyResource | implemented | implemented |
| pfnSetDisplayMode | NULL | implemented |
| pfnPresent | NULL | NULL |
| pfnFlush | NULL | NULL |
| pfnCreateVertexShaderFunc | NULL | implemented |
| pfnDeleteVertexShaderFunc | NULL | implemented |
| pfnSetVertexShaderFunc | NULL | implemented |
| pfnCreateVertexShaderDecl | implemented | implemented |
| pfnDeleteVertexShaderDecl | implemented | implemented |
| pfnSetVertexShaderDecl | implemented | implemented |
| pfnSetVertexShaderConstI | NULL | implemented |
| pfnSetVertexShaderConstB | NULL | implemented |
| pfnSetScissorRect | implemented | implemented |
| pfnSetStreamSource | implemented | implemented |
| pfnSetStreamSourceFreq | NULL | implemented |
| pfnSetConvolutionKernelMono | NULL | stub |
| pfnComposeRects | NULL | stub |
| pfnBlt | implemented | implemented |
| pfnColorFill | implemented | implemented |
| pfnDepthFill | NULL | implemented |
| pfnCreateQuery | implemented | implemented |
| pfnDestroyQuery | implemented | implemented |
| pfnIssueQuery | implemented | implemented |
| pfnGetQueryData | implemented | implemented |
| pfnSetRenderTarget | implemented | implemented |
| pfnSetDepthStencil | implemented | implemented |
| pfnGenerateMipSubLevels | NULL | implemented |
| pfnSetPixelShaderConstI | NULL | implemented |
| pfnSetPixelShaderConstB | NULL | implemented |
| pfnCreatePixelShader | NULL | implemented |
| pfnDeletePixelShader | NULL | implemented |
| pfnCreateDecodeDevice | NULL | stub |
| pfnDestroyDecodeDevice | NULL | stub |
| pfnSetDecodeRenderTarget | NULL | stub |
| pfnDecodeBeginFrame | NULL | stub |
| pfnDecodeEndFrame | NULL | stub |
| pfnDecodeExecute | NULL | stub |
| pfnDecodeExtensionExecute | NULL | stub |
| pfnCreateVideoProcessDevice | NULL | stub |
| pfnDestroyVideoProcessDevice | NULL | stub |
| pfnVideoProcessBeginFrame | NULL | stub |
| pfnVideoProcessEndFrame | NULL | stub |
| pfnSetVideoProcessRenderTarget | NULL | stub |
| pfnVideoProcessBlt | NULL | stub |
| pfnCreateExtensionDevice | NULL | stub |
| pfnDestroyExtensionDevice | NULL | stub |
| pfnExtensionExecute | NULL | stub |
| pfnCreateOverlay | NULL | stub |
| pfnUpdateOverlay | NULL | stub |
| pfnFlipOverlay | NULL | stub |
| pfnGetOverlayColorControls | NULL | stub |
| pfnSetOverlayColorControls | NULL | stub |
| pfnDestroyOverlay | NULL | stub |
| pfnDestroyDevice | implemented | implemented |
| pfnQueryResourceResidency | NULL | stub |
| pfnOpenResource | implemented | implemented |
| pfnGetCaptureAllocationHandle | NULL | stub |
| pfnCaptureToSysMem | NULL | stub |
| pfnLockAsync | NULL | stub |
| pfnUnlockAsync | NULL | stub |
| pfnRename | NULL | NULL (selects synchronous Lock) |
| pfnCreateVideoProcessor | NULL | stub |
| pfnSetVideoProcessBltState | NULL | stub |
| pfnGetVideoProcessBltStatePrivate | NULL | stub |
| pfnSetVideoProcessStreamState | NULL | stub |
| pfnGetVideoProcessStreamStatePrivate | NULL | stub |
| pfnVideoProcessBltHD | NULL | stub |
| pfnDestroyVideoProcessor | NULL | stub |
| pfnCreateAuthenticatedChannel | NULL | stub |
| pfnAuthenticatedChannelKeyExchange | NULL | stub |
| pfnQueryAuthenticatedChannel | NULL | stub |
| pfnConfigureAuthenticatedChannel | NULL | stub |
| pfnDestroyAuthenticatedChannel | NULL | stub |
| pfnCreateCryptoSession | NULL | stub |
| pfnCryptoSessionKeyExchange | NULL | stub |
| pfnDestroyCryptoSession | NULL | stub |
| pfnEncryptionBlt | NULL | stub |
| pfnGetPitch | NULL | stub |
| pfnStartSessionKeyRefresh | NULL | stub |
| pfnFinishSessionKeyRefresh | NULL | stub |
| pfnGetEncryptionBltKey | NULL | stub |
| pfnDecryptionBlt | NULL | stub |
| pfnResolveSharedResource | NULL | stub |
| pfnVolBlt1 | implemented | implemented |
| pfnBufBlt1 | implemented | implemented |
| pfnTexBlt1 | implemented | implemented |
| pfnDiscard | NULL | stub |
| pfnOfferResources | NULL | stub |
| pfnReclaimResources | NULL | stub |
| pfnCheckDirectFlipSupport | NULL | stub |
| pfnCreateResource2 | implemented | implemented |
| pfnCheckMultiPlaneOverlaySupport | NULL | stub |
| pfnPresentMultiPlaneOverlay | NULL | stub |
| pfnReserved1 | NULL | NULL |
| pfnFlush1 | implemented | implemented |
| pfnCheckCounterInfo | implemented | implemented |
| pfnCheckCounter | stub | stub |
| pfnUpdateSubresourceUP | stub | stub |
| pfnPresent1 | implemented | implemented |
| pfnCheckPresentDurationSupport | NULL | stub |
| pfnSetMarker | stub | stub |
| pfnSetMarkerMode | stub | stub |
| pfnTrimResidencySet | stub | stub |
| pfnAcquireResource | NULL | NULL |
| pfnReleaseResource | NULL | NULL |

## Dear ImGui startup on the experimental shader-frame profile

The WDDM INF copies the combined UMD and lists it first in UserModeDriverName.
The nvumd-discover switches leave the D3D9 HAL disabled. DXVA2's HAL device
failure is consistent with that configuration. The recorded ImGui exit 1 covers
both Direct3DCreate9 and CreateDevice. Its modified example reads the back buffer
and exits before Present. The d3d9-shader-frame profile enables hardware vertex
processing for the upstream example's requested CreateDevice flags.

| Application operation | Driver or runtime path |
| --- | --- |
| Windowed HAL, hardware vertex processing, automatic D16 | GetCaps and format enumeration, CreateDevice, CreateResource, SetDepthStencil |
| Font upload and dynamic VB/IB writes | CreateResource, Lock, Unlock; bound indexed draws consume the CPU buffer before returning |
| Save/restore, transforms, viewport, scissor, blend, MODULATE and sampler | StateSet for predefined ALL blocks; SetTransform, SetViewport, SetScissorRect, SetRenderState, SetTextureStageState and SetTexture |
| Submit the font mesh and present | SetVertexShaderDecl, SetStreamSource, SetIndices, DrawIndexedPrimitive, Present |
| TestCooperativeLevel and windowed Reset | Runtime operations. The Windows probe releases default-pool resources and recreates them after resizing. |

| Selected shader-frame D3DCAPS9 field | UMD value |
| --- | --- |
| DevCaps / Caps2 | Hardware rasterization, hardware transform and light, dynamic textures |
| RasterCaps / PrimitiveMiscCaps | Scissor test, color write, blend operations, separate alpha, all cull modes |
| PresentationIntervals | ONE and IMMEDIATE |
| MaxTextureWidth / MaxTextureHeight | 8192 / 8192 |
| MaxStreams / MaxStreamStride / MaxVertexIndex | 8 / 2048 / 65535 |
| MaxPrimitiveCount | 65535 |
| MaxTextureBlendStages / MaxSimultaneousTextures | 8 / 8 fixed-function |
| VertexShaderVersion / PixelShaderVersion / MaxVertexShaderConst | 3.0 / 3.0 / 256 |
| NumSimultaneousRTs / MaxAnisotropy | 4 / 16 |

Microsoft lists 65535 primitives and eight fixed-function texture stages and
simultaneous textures for full level 9_1 access. The frame profile meets the primitive count and compiles all eight stages.
The UMD validates the source vertices before splitting a draw across 64 KiB uploads.
Triangle strips preserve winding and fans retain their first vertex. The generated pixel shader
supports independent RGB and alpha MODULATE, ADD and SELECTARG1/2 with diffuse,
current and sampled texture arguments and eight sets of texture coordinates. Its shader versions describe an experimental implementation.
The figures above are the UMD's answers; the Windows probe logs the runtime's
public caps before requesting a device. A Basic Render comparison for this
profile is pending. See [Microsoft's requirements](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/required-direct3d-9-capabilities),
[the D3DCAPS9 fields](https://learn.microsoft.com/en-us/windows/win32/api/d3d9caps/ns-d3d9caps-d3dcaps9)
and the [previous guest measurements](d3d9-hal-caps.md).
