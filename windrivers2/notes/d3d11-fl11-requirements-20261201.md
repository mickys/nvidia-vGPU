# Feature level 11_0: Microsoft's requirements against the tree (card #281, first piece, 2026-12-01)

Follows `d3d11-fl11-survey-20261201.md`, whose list was only what the cards and the tree named. Offline: a CPU
measurement and a code reading at `324de49f`. **Nothing ran on a GPU or guest, and no Windows runtime was involved.**
The driver is unchanged.

## Sources

Fetched 2026-12-01 from learn.microsoft.com, not copied into the tree:

- "Direct3D feature levels" (`windows/win32/direct3d11/overviews-direct3d-11-devices-downlevel-intro`, SHA-256 of the
  page as fetched `0cc06e94afb59b42ef8bd539897d8ff63269c2f43e878c0da9bc69f10de56913`), the 11_0 column of its
  **Direct3D 11 table**, the one that also has the 10_x and 9_x columns. The page has another table with an 11_0
  column, which runs up to the Direct3D 12 levels, and **the two disagree**: target-independent rasterization at 11_0
  is Yes in the Direct3D 11 table (10_1 too) and No in the other, and the shader model reads 5.0 in the first and 5.1
  in the other.
- "Format support for Direct3D feature level 11.0 hardware" (`windows/win32/direct3ddxgi/format-support-for-direct3d-11-0-feature-level-hardware`,
  SHA-256 `6f7c91a7d296053a72edbbc42be523e713d0ecf860fcd3f521aedd51de25595a`), one table for each of 115 format numbers.

These two pages are not the whole of the Direct3D 11 documentation: its resource limits, compute thread limits and
the rest were not read.

## Formats

**How it was measured.** A throwaway program (the card's evidence has it) compiled the user-mode driver with the
Makefile's default switches, built the D3D11 table with `osvgpu_init_11_table`, and for every format number asked the
table's `CheckFormatSupport`, `CheckMultisampleQualityLevels` (4 and 8) and, for a 64x64 single-level 2D texture, its
resource size query: with each of the shader-resource, render-target and depth-stencil binds, with shader resource
plus render target, and with creation data (shader-resource bind, default and immutable usage, tight pitch). "Yes" in a
Texture2D row means one of those queries accepted it; another shape of the same format may be refused or accepted.
**A size query is not a created, drawn or sampled texture.**

The answers depend on feature bits the miniport reports. Which bits a default miniport reports was not computed, so
there are two columns that bracket it: only the bit the adapter needs to open, and every bit set. The last column is a
build with the 4x opt-in (`OSVGPU_INTERNAL_RGBA8_4X=1`) and its per-process qualification on.

| Required at 11_0 | Formats | Yes: needed bit only | Yes: every bit | Yes: every bit, 4x opt-in |
| --- | --- | --- | --- | --- |
| Texture2D: some size query accepts it | 114 | 19 | 24 | 24 |
| Shader sample: a Texture2D size query with a shader-resource bind accepts it | 58 | 11 | 16 | 16 |
| Shader sample: `CheckFormatSupport` says `SHADER_SAMPLE` | 58 | 8 | 12 | 12 |
| Render target: `CheckFormatSupport` says `RENDERTARGET` | 51 | 8 | 9 | 12 |
| Render target: the size query with the render-target bind | 51 | 8 | 9 | 9 |
| Blendable: `CheckFormatSupport` says `BLENDABLE` | 32 | 8 | 9 | 9 |
| Depth/stencil: the size query with the depth-stencil bind | 4 | 4 | 4 | 4 |
| 4x MSAA render target: 4x quality levels above 0 | 50 | 0 | 0 | 8 |
| 8x MSAA render target: 8x quality levels above 0 | 47 | 0 | 0 | 0 |
| MSAA load: `CheckFormatSupport` says `MULTISAMPLE_LOAD` | 53 | 0 | 0 | 0 |

- **With every bit, the required render-target formats it answers are nine:** RGBA16_FLOAT, RG32_FLOAT, RGB10A2_UNORM,
  RGBA8 and BGRA8 (UNORM and sRGB), R8_UNORM and A8_UNORM. The three the 4x opt-in adds in that row (RGBA8 UINT, SNORM
  and SINT) are answered only so that the runtime creates a 4x test device (card #155); no such texture is made.
- **The two kinds of answer disagree.** With every bit these are accepted by a size query while `CheckFormatSupport`
  answers 0: RGBA32_FLOAT, BGRX8 (UNORM and sRGB) and BC3_UNORM_SRGB (and, as one would expect for storage formats,
  the typeless and depth ones). BGRX8 and RGBA32_FLOAT are taken only with creation data (or, for RGBA32_FLOAT, as a
  staging texture, which this measurement did not ask for).
- No size query accepted: the three-component 32-bit formats, every integer, SNORM and 16-bit UNORM colour format,
  R32_FLOAT, R16_FLOAT and R16G16_FLOAT, R11G11B10_FLOAT, BC2, BC4, BC5, BC6H, BC7, the packed 16-bit and video
  formats, and the 10-bit XR format (the list is not complete here). The card's evidence lists every format by name,
  met and missing, per row.

**Columns of the format page not measured:** "Format Support" (103 formats required) and "Other Multisample Count RT"
(1); buffer, vertex and index buffer, stream output, 1D, 3D and cube textures, `ld`, comparison and gather sampling,
mips and their generation, logic ops, every UAV column, CPU locking, multisample resolve, scan-out, casting, video,
sharing; and, with no format required in them, 1-bit mono filtering and tiled resources.

## The 11_0 column of the Direct3D 11 feature level table

"Met" and "not met" are readings of the code, with the symbol to look at. "Not checked" means just that.

| Requirement | In the tree | Status |
| --- | --- | --- |
| WDDM driver model: 1.x | The miniport reports WDDM 2.9 (`DXGKDDI_WDDMv2_9`), newer than 1.x, which is read here as a minimum | Met |
| Shader model 5.0 | `osvgpu_shader_validate` takes version 5.0 for vertex, pixel and geometry programs and refuses hull, domain and compute ones. Which SM5 instructions compile was not checked | Not met |
| Geometry shader | **A default build drops every draw with a geometry shader bound** (`osvgpu_prepare_draw`, `OSVGPU_INTERNAL_GEOMETRY_DRAW=0`); with the switch, one narrow draw shape | Not met |
| Stream out | No source under `src/um` puts `CreateGeometryShaderWithStreamOutput` or `DrawAuto` into a Direct3D 10 or 11 device table (the one mention is a size query of the D3D12 table) | Not met |
| Compute shader | The 11 table's compute slots are empty; a private test qualification fills three (#279) | Not met |
| Hull and domain shaders | Slots empty; no miniport command (#280, #301) | Not met |
| UAV slots: 8 | The output-merger bind rejects any UAV (`osvgpu_set_render_targets_11`, #285) | Not met |
| BC4/BC5, BC6H/BC7 | No size query accepts any of them (above) | Not met |
| Texture resource arrays | Some formats only, several behind miniport bits; a staging or tiled array is bounded by `OSVGPU_UMD_MAX_ARRAY_SUBRESOURCES` (32). The full rules were not enumerated | Partly |
| Cube map arrays | The 11 shader-resource view takes one cube only (`osvgpu_translate_srv_11`, `NumCubes != 1`) | Not met |
| Extended formats (BGRA) | BGRA8 as above; BGRX8 textures are taken with data but `CheckFormatSupport` answers 0 | Partly |
| 10-bit XR format | No size query accepts it | Not met |
| Max texture dimension 16384 | `OSVGPU_UMD_MAX_TEXTURE_DIMENSION` is 8192 | Not met |
| Max cube map dimension 16384 | The same limit; cubes are RGBA16_FLOAT only | Not met |
| Max volume extent 2048 | No `Texture3D` can be created (#216) | Not met |
| Max anisotropy 16 | The sampler packet has ratios 1, 2, 4, 6, 8, 10, 12 and 16 (`osvgpu_aniso_packet_mode`) | Partly |
| Input slots 32 | 32 vertex buffer slots; an input element's slot must be below 32 | Met |
| Simultaneous render targets 8 | Eight slots (`render_targets`); which formats and states work with several targets was not checked | Partly |
| Occlusion queries | `osvgpu_create_query` takes event queries only | Not met |
| Mirror once | Sampler address mode 5 (card #68, compared natively then) | Met |
| Max texture repeat, primitive count, vertex index; alpha-to-coverage; separate alpha blend; independent write masks; overlapping vertex elements; instancing semantics; non-power-of-two textures; logic ops and other optional rows; typed UAV loads; target-independent rasterization (on which the page's two tables disagree, above); UAV-only forced sample count | | Not checked |

Several of the rows marked not met are also **feature level 10 requirements** in the same table: geometry shaders,
stream out, occlusion queries, 3D textures (maximum volume extent 2048) and BC4/BC5 at 10_0 and 10_1, and cube map
arrays at 10_1. The format requirements of feature level 10 are on separate pages, not read. The driver offers 10_0
and 10_1 today.

## Not in this piece

The `ps_5_0` `Texture2DMS` load and size evidence the card names: those cases need an 11_0 device, and none can be
created (#282). The format columns not measured, the "not checked" rows and the rest of Microsoft's documentation.
All of it is card #304.
