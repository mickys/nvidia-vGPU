# Native offscreen RGBA16F

The [G03 surface conformance probe](g03-d3d11-surface-20261119.md)
independently reproduced a failure to create an offscreen
`DXGI_FORMAT_R16G16B16A16_FLOAT` texture. The browser evidence does not
attribute its failure to this format.

The typed format now uses eight bytes per texel. Default render targets use
one block-linear level. Shader-only, immutable, transfer-only and staging
textures use pitch-linear storage. The UMD and KMD validate the format and
backing dimensions. Tiled uploads and copies use 16-byte GOB sectors. FP16
copies use the ordered allocation-lock path, including region copies and
copies to staging for readback.

Clear and draw use the NVIDIA `RF16_GF16_BF16_AF16` color-target format
(`0xca`). Tiled target width is programmed in texels and array pitch in
32-bit words. Pitch-linear and block-linear texture headers use
`R16_G16_B16_A16` (`0x03`), `NUM_FLOAT` (`0x07`) for every component, and
the RGBA swizzle. [NVIDIA 535 clc597.h](https://github.com/NVIDIA/open-gpu-kernel-modules/blob/535.104.05/src/common/sdk/nvidia/inc/class/clc597.h) · [NVIDIA clc997tex.h](https://github.com/NVIDIA/open-gpu-doc/blob/master/classes/3d/clc997tex.h)

The resource scope is single-sample, one mip, one slice, and typed Texture2D
with matching RTV and SRV formats. Typeless aliases, mip chains and generation,
multisampling, shared resources, primary/Present, DXGI Blt, scanout, and the
8-bit 2D GPU copy path are unsupported for FP16.

## Exact probe

Build from the repository root with
`make -C windrivers2 build/osvgpu-d3d11-fp16-test.exe`.
Each invocation uses a 15-second watchdog and returns 3 on timeout.

On G03, run each mode as a separate process against the qualified candidate
environment:

```powershell
.\osvgpu-d3d11-fp16-test.exe warp
.\osvgpu-d3d11-fp16-test.exe hardware
```

Hardware mode requires the OSVGPU UMD and checks the requested adapter
identity. The probe compares all four binary16 words of all 209 texels at
each checkpoint. It covers padded initial uploads, clear, offset region
copy, tiled and linear updates, draw, additive blending, and point sampling
from each layout. Negative and greater-than-one values expose clamping and
UNORM substitutions. The result also checks the device removal status.
