# G03 browser format queries

The native query probe ran on the restored .330 G03 baseline. It created
D3D11 FL10.1 devices with BGRA support on the explicit NVIDIA and WARP
adapters, verified the actual adapter LUIDs, and collected
`CheckFormatSupport`, `D3D11_FEATURE_FORMAT_SUPPORT2`, and one- and
four-sample quality results for 16 DXGI formats. Both devices remained
healthy. The probe did not create textures or swap chains, compile shaders,
or submit rendering work.

| Native FL10.1 query | NVIDIA .330 | WARP |
| --- | --- | --- |
| BGRA8 and RGBA8 UNORM | Texture2D, shader sample, render target, blendable, display, shareable | Same listed bits |
| BGRA8 and RGBA8 sRGB | Texture2D, shader sample, render target, blendable, shareable | Same listed bits |
| R8, RG8, R16, RG16 UNORM | Basic support succeeds, Support2 returns E_FAIL | Basic support succeeds, Support2 reports shareable |
| NV12 and P010 | Basic support and Support2 return E_FAIL | Both succeed, Support2 reports shareable |
| Four-sample BGRA8 and RGBA8 UNORM | S_OK, zero quality levels | S_OK, one quality level |

Support flags describe what the public runtime reports. Shareable in this
test does not verify shared handle creation, opening a resource, or access in
a browser GPU process.

The archived .344 Brave startup reports identify NVIDIA ANGLE D3D11 and
Microsoft ANGLE D3D11 WARP, both sandboxed. Both expose
`GL_EXT_texture_format_BGRA8888`, report DirectComposition available, and
report no BGRA8, NV12, or P010 overlay support. WARP still passed all twelve
WebGL 2 readback samples. NVIDIA failed context creation after Viz logged
an invalid Skia backend format. Code Integrity event 3033 also rejected
the shader compiler DLL in all three fatal Viz GPU PIDs. The Viz output
does not identify a DXGI format. See the paired
`retry-*-gl2-gpu-start.json` and browser logs under
`/mnt/data/g03-344/browser/`.

This rules out a missing BGRA8 extension or lack of reported overlay
support as the sole explanation for the archived browser split. The basic
native color capabilities are present on .330. The exact .344 operation
behind the invalid Skia backend format remains unidentified. The .348
native test independently observed a DirectComposition visibility failure
with exact framebuffer readback (0/32 desktop samples for DComp versus
28/32 for ordinary HWND). These were different revisions and workloads.
The browser failure cannot be assigned to the native DComp failure or to
the observed NV12, P010, and single-/dual-channel sharing differences.

The probe and its Make target are diagnostic. No UMD capability change
was made on the basis of these results. G03 remained on .330, with its
original domain, mdev, disk chain, EFI, TPM, and policy. The staged
probe was removed. This run did not launch Brave or exercise the host
reset prototype.
