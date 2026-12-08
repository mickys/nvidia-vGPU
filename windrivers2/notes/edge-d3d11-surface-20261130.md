# Edge forced onto the vGPU: what fails (card #48), 2026-11-30

Edge 158.0.4370.45, slot c01, trace trial 2026.11.29.5131 (`58df21a4`) with
user-mode driver swaps and the legacy Edge visible-pixel probe with
`--use-angle=d3d11 --ignore-gpu-blocklist --use-adapter-luid=<vGPU>
--disable-features=msEdgeWelcomePage,SkiaGraphite --disable-gpu-sandbox`
(diagnostic: no sandbox). Default Edge renders through WARP and was not changed.

## Result

**Edge still does not render on the vGPU.** One failing driver call is fixed.
A second failure remains whose cause is not known.

| Step | Driver | GPU process |
| --- | --- | --- |
| 1 | trial 5131 | ANGLE's `ResourceManager11::allocate` reports `GL_OUT_OF_MEMORY`, the WebGL context is lost, then `glBeginRasterCHROMIUM: failed to create surface` |
| 2 | typeless depth buffer admitted | `CreateShaderResourceView` of that buffer refused; the process stops on a fatal check in `skia_output_surface_impl.cc` |
| 3 | its depth view admitted | WebGL runs on the vGPU (`ANGLE (NVIDIA, Open Source vGPU WDDM Miniport ... vs_4_1 ps_4_1)`), then `Unable to initialize SkSurface`; the process still crashes 3 times and Edge falls back |

The call in steps 1 and 2: a 160x120 `DXGI_FORMAT_R24G8_TYPELESS` default-usage
texture with the depth-stencil and shader-resource bind flags (`0x48`), which the
driver accepted only as the CPU stencil readback, and an
`R24_UNORM_X8_TYPELESS` view of it. The fatal check's
`backend_format.isValid()=0` also appears when step 1's driver loses the
context in another GPU process, so it is not by itself a format answer.

With the final change, three runs showed no refused resource or view, no
rejected draw, no `SetErrorCb` and no `GL_OUT_OF_MEMORY` in either trace or Edge
log. `Unable to initialize SkSurface` follows no logged GL error and no failing
driver call.

## What is not known about the remaining failure

It was not established which capability or call makes Skia give up. One
difference from what feature level 10 requires is visible in the traces: of the
formats Edge asked about, `CheckFormatSupport` reports render targets only for
RGBA8 and BGRA8 (both also sRGB), RGB10A2, RGBA16F and RG32F, and no
multisample count above 1. Nothing here shows that this is the cause. A
diagnostic that added only the `MULTISAMPLE_RENDERTARGET` bit, with no sample
count behind it, made `eglInitialize` fail with "No available renderers".

A next step would be a build of ANGLE with logging, or a D3D11 program that
repeats ANGLE's capability queries on WARP at feature level 10_1 and on the
vGPU and compares what each derives.

## Skia Graphite

Not implemented. It needs `ConstantBufferOffsetting` (a Direct3D 11.1 device
interface, which the driver does not expose) and, from card #33, the feature
level 11_0 device creation also fails. Both are large interfaces, and the plain
Ganesh path above does not work yet.

## The typeless depth buffer

A `R24G8_TYPELESS` default-usage resource bound for depth, with or without the
shader-resource flag, is now stored and treated as `D24_UNORM_S8_UINT`. Its
`R24_UNORM_X8_TYPELESS` view can be created, but **sampling it is not
supported**: a draw whose shader reads it is refused in the user-mode driver.
An application that uses such a view for shadow mapping now fails at the draw
instead of at resource creation. `osvgpu-d3d11-clear-test --copy-d24s8-typeless`
checks it with exact pixels.
