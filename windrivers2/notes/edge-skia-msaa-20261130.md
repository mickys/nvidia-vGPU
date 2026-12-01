# Edge on the vGPU: why Skia gives up (card #75), 2026-11-30

Edge 158.0.4370.45, slot c02, base b0004 with release driver 2026.11.30.6000,
vGPU as the only display. Command as in `edge-d3d11-surface-20261130.md`
(`--use-angle=d3d11 --ignore-gpu-blocklist --use-adapter-luid=<vGPU>
--disable-features=msEdgeWelcomePage,SkiaGraphite --disable-gpu-sandbox`).
Default Edge was not changed.

**Later (card #239, 2026-12-01):** with a build of `OSVGPU_INTERNAL_RGBA8_4X=1` and `OSVGPU_RGBA8_4X_QUALIFY=1` in
Edge's environment, Edge forced onto the vGPU drew a probe page and passed its screen check; without the variable it
did not pass the check (one run each). This does not show that Edge draws nothing without the variable: in the first
boot without it, the page was drawn after Edge's GPU process fell back to software rendering. Flags, limits and
what it asked for are in `d3d11-byte-textures-20261130.md`, last section. Default builds are unchanged, and the result
below is about them.

## Result

**The capability is multisampling: the vGPU reports no 2x, 4x or 8x quality
level for any format.** Edge still does not render on the vGPU. Real 4x MSAA is
not implemented here (see below), so nothing in the driver changed.

The failure still happens on the release driver: `Unable to initialize
SkSurface`, then the fatal check in `skia_output_surface_impl.cc`
(`backend_format.isValid()=0`), three GPU process exits and a fallback to WARP.
It is not a failing driver call, which is why #48's traces showed none.

## The chain

1. **Direct3D 11.** `tools/d3d11_caps_dump.c` on both adapters at feature level
   10_1: on the vGPU every format answers a quality level at 1 sample only, and
   no format has `MULTISAMPLE_RENDERTARGET`. WARP capped to 10_1 answers 2x, 4x
   and 8x for 71 formats.
2. **ANGLE.** Edge links ANGLE into `msedge.dll`, so its own report was read
   (`tools/edge_gpu_info.ps1`). Both adapters give `OpenGL ES 3.0 (ANGLE
   2.1.49063)` with `GL_OES_rgb8_rgba8` and `GL_EXT_texture_format_BGRA8888`.
   `maxMsaaSamples` is **0 on the vGPU, 16 on WARP**. The only extensions WARP
   has and the vGPU lacks are `GL_ANGLE_multiview_multisample`,
   `GL_ANGLE_shader_pixel_local_storage(_coherent)`,
   `GL_EXT_conservative_depth`, `GL_EXT_texture_compression_bptc`,
   `GL_OES_sample_variables`, `GL_OES_shader_multisample_interpolation`,
   `GL_OVR_multiview` and `GL_OVR_multiview2`.
3. **Skia.** In `GrGLCaps::setupSampleCounts` (`src/gpu/ganesh/gl/GrGLCaps.cpp`,
   Skia `main` read on 2026-11-30; the exact revision inside Edge 158 is not
   known), for ES 3.0 and a colour format that can be multisampled the list of
   sample counts is filled **only if `GL_NUM_SAMPLE_COUNTS` is not 0**, and the
   1x entry is added in the same block. With a count of 0 the list stays empty,
   `getRenderTargetSampleCount(1, format)` returns 0, and no colour type has a
   renderable format: `defaultBackendFormat(..., renderable)` is invalid.
   Feature level 10_1 requires 4x, so ANGLE never sees a count of 0 on a
   conforming adapter.

## Check by a diagnostic driver

A throwaway user-mode driver (trace build of `80f2e2d4`, swapped into the
booted child; **not in the tree**) changed two answers only: one quality level
at 4x and the `MULTISAMPLE_RENDERTARGET` bit, for the formats WARP reports.

| | release 6000 | diagnostic |
| --- | --- | --- |
| `maxMsaaSamples` in Edge's report | 0 | 1 (why 1 and not 4 was not examined) |
| `Unable to initialize SkSurface` | 5 in the final run | 0 |
| fatal `backend_format.isValid()=0` | 3 | 0 |
| GPU process exits | 3 | 3, for the next reason below |

So the sample counts are what Skia lacked. **Edge still does not render with the
diagnostic.** The next failure is `SharedContextState lost due to
GL_OUT_OF_MEMORY`. In each of the three GPU process traces the only refused call
is a 2048x2048 `R8_UNORM` texture, default usage, shader-resource bind, one
level, one sample (asked twice). What comes after it is not known.

A first version of the diagnostic answered 4x for typed formats only. The
runtime then failed device creation (`eglInitialize: No available renderers`):
the trace ends at the first 4x answer, `R32G32B32A32_FLOAT`, whose typeless
parent had answered 0. Answering whole format families, typeless included,
creates the device. This is probably also why #48's attempt that added only the
render-target bit failed; that attempt was not repeated.

## Why 4x MSAA is not implemented here

Reporting the counts without the feature would make applications, and Skia's own
multisampled path rendering, draw into surfaces the driver cannot make. The
driver has only the opt-in qualification profile
(`g03-rgba8-4x-native-qualification.md`: offscreen RGBA8 and D24S8, one level,
no multisample loads). A real implementation needs 4x render targets and depth
buffers in the formats feature level 10_1 requires (BGRA8 among them), their
memory layouts, resolve, `Texture2DMS` loads in the shader compiler, sample
masks and alpha-to-coverage. That is a feature of its own, filed as a follow-up
card, as is the `R8_UNORM` texture.

## Tool changes

- `tools/d3d11_caps_dump.c`: build with
  `x86_64-w64-mingw32-gcc-posix -std=c11 -Wall -Wextra -Werror -static -o d3d11_caps_dump.exe tools/d3d11_caps_dump.c -ld3d11 -ldxgi -ldxguid`,
  run `d3d11_caps_dump.exe hardware` and `d3d11_caps_dump.exe warp 10 1`.
- `tools/edge_gpu_info.ps1`: new.
- `tools/check_desktop_browser.ps1`: `-Display` now defaults to the primary
  screen. With no emulated VGA the vGPU is `DISPLAY1` and the old default
  `DISPLAY2` stopped the script with no output.
