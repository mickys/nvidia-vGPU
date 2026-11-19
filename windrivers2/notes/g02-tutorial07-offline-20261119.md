# G02 Tutorial07 offline comparison

Integrated source `53ec673` was compared with the pinned Tutorial07 sample
used for the G02 FL10.1 staging captures. The archived shader
`/mnt/data/g02-344/Tutorial07.fxh` has SHA-256
`8079b1303174e4b5191e54c8c94cf445a955065bb3e6450d82cb7e93ec727473`.
It matches the shader hash logged by the native WARP cube run.

| Tutorial07 workload | UMD support and qualification |
| --- | --- |
| The VS takes float4 POSITION and float2 TEXCOORD. The IA supplies RGB32_FLOAT at byte 0 and RG32_FLOAT at byte 12 in a 20-byte stream. Direct3D fills the missing position W with 1. The draw uses 36 R16_UINT indices, zero offsets/base and triangle-list topology. | The UMD passes register, format, offset and stride in the draw packet. The portable encoder supports both attribute widths, and the C997 definitions identify the corresponding float encodings. The .269 indexed control matched WARP for both index widths and several offsets and bases. The .319 interactive control used indexed, textured, depth-tested draws with a float4 position and a D32 depth view. Tutorial07's exact float3 fetch and clip-space coverage remain unverified on hardware. |
| CPU uploads the transposed World, View and Projection matrices. The VS applies row-vector multiplication in that order, with World at b2, View at b0 and Projection at b1. The PS samples t0 with s0 and multiplies by b2 at byte 64. The same 80-byte World/tint buffer is bound in both stages. | Microsoft FXC emits twelve DP4 instructions in the VS and SAMPLE followed by MUL in the PS. The compiler reports VS CB mask 0x7 and PS CB/SRV/sampler masks 0x4/0x1/0x1. The UMD uses shader masks to gather resources per stage and deduplicates the shared allocation. The existing UMD harness covers shared VS/PS constant-buffer references. It does not measure matrix arithmetic on the GPU. |
| The archived DDS is 256×256 RGBA8 with a single mip and no texture-array or cube-map requirement. The sampler requests linear min/mag/mip filtering, wrap on all axes and the full LOD range. | The sampler path admits linear filtering and wrap. With one mip the view only exposes level zero. G02 .340 and .345 matched WARP on mixed textured MRT readbacks, exercising texture sampling and color writes with different shaders and geometry. |
| The sample binds a single RGBA8 discard back buffer and a same-size, single-sample D24_UNORM_S8_UINT view. It uses default back-face culling, depth clipping, LESS depth testing and depth writes with stencil disabled. | The UMD encodes these defaults when no explicit rasterizer or depth state is bound. The .314 default-depth tests and .292 packed-depth tests in PLAN.md cover the relevant behavior separately. |
| Each frame clears color to MidnightBlue, clears depth to 1, updates b2, binds shaders and resources, and calls DrawIndexed. The ordinary path follows with Present(0,0), while staging exits before Present. | The .319 displayed control covered the combination of indexed geometry, texture and depth. In .345, Tutorial07 Present succeeded on NVIDIA DISPLAY2 and remained occluded on VGA, without proving visible cube pixels. HWND resize in this sample leaves the back-buffer dimensions unchanged. |

The matching WARP clear image contains 367,734 MidnightBlue pixels. The
734×501 cube capture changed 51,982 pixels, and all 367,734 RGBA pixels
match the earlier WARP cube capture. Round 2 NVIDIA .325 stopped after the
calibration clear with native exit `0xc0000005` before CreateQuery returned.
The guard skipped the hardware cube. The prior staging-map timeout and
hardware cube coverage remain open. The CPU comparison found no driver
defect to fix.

## Replay the shader regression

Compile the probe from the repository root. In Windows, use the SDK FXC
and the archived shader as shown, then pass the compiler DLL from a
directory containing its companion dependencies. A local Wine runner can
also execute these commands with Windows paths.

```sh
x86_64-w64-mingw32-gcc -std=c11 -Wall -Wextra -Werror -Iwindrivers2/include \
  windrivers2/tools/compiler_abi_probe.c -o compiler-abi-probe.exe
```

```bat
fxc /nologo /Ges /E VS /T vs_4_0 /Fo vs.dxbc Tutorial07.fxh
fxc /nologo /Ges /E PS /T ps_4_0 /Fo ps.dxbc Tutorial07.fxh
compiler-abi-probe.exe osvgpu-shader-compiler.dll vs.dxbc vs.code vs.sph --tutorial07-vs
compiler-abi-probe.exe osvgpu-shader-compiler.dll ps.dxbc ps.code ps.sph --tutorial07-ps
```

Both stages passed under Wine with the .345 qualification DLL and the
fully source-built compiler DLL. The pair emitted byte-identical code and
SPHs across DLLs, with 880 VS bytes and 208 PS bytes. The existing t3/s5
texture mode passed. The Tutorial07 PS mode rejected a VS and a PS with
different bindings. These checks exercise the compiler ABI using the UMD's
request flags and verify draw-admissible metadata. They leave GPU execution
and visible presentation unverified.

`make test` and the Windows UMD draw harness passed. Logs and replay commands
are in `/tmp/vgpu-f296-batch/G02-round4-evidence/`. This round used local
processes and archived data. It made no guest or virtualization-host changes.
