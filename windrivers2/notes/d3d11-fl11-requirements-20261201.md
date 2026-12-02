# Feature level 11_0: Microsoft's requirements against the tree (card #281, first piece, 2026-12-01)

Follows `d3d11-fl11-survey-20261201.md`, whose list was only what the cards and the tree named. Offline: a CPU
measurement and a code reading at `324de49f`. **Nothing ran on a GPU or guest, and no Windows runtime was involved.**
The driver is unchanged. **Card #304's first piece (same day) measured the format table again at `62defb84`** with the
default miniport's own feature words, and added five columns of the format page; the level table's rows are still the
reading at `324de49f`, except the cube map row and the rows card #351 added or split off (last section).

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

The answers depend on feature bits the miniport reports. **A miniport built with the Makefile's defaults reports
`features` `0x80012dfd`, `reserved` (the second feature word) `0x00000001` and `features3` `0x2d000000`**: the bytes
its own query function returns in `test-wddm-c6-callbacks` (the `C6_ADAPTER_INFO` line). A miniport built with
`OSVGPU_INTERNAL_RGBA8_4X=1` reports the same. Only four of the 18 bits set in these words depend on a build switch,
and those switches are on by default: `OSVGPU_INTERNAL_VULKAN_BUFFER_COPY` (one bit of `features` and the one in
`reserved`), `OSVGPU_INTERNAL_BC3_SAMPLE` and `OSVGPU_INTERNAL_BC1_SRGB_SAMPLE` (one bit of `features` each). The query
function sets the other 14 with no condition; switches that are off by default can add bits
(`OSVGPU_INTERNAL_FP16_CUBE_STORAGE=1` adds `0x4000` to `features`). Which switches release and trial packages use
is in the last section (card #321); card #320 checked release 6000 for cube maps, in the section before it. "Default
miniport" below is the driver given that record; "every bit" sets all bits of the three words and is an upper bound,
not a build. "4x opt-in" is a user-mode driver built with
`OSVGPU_INTERNAL_RGBA8_4X=1` with its per-process qualification on. (#281's first table had instead only the one bit
the adapter needs to open, which is well below the default: five formats' answers differ.)

The other shapes were asked the same six questions as Texture2D, with one level and with a full chain of seven, 64
texels wide (the 3D texture 64x64x4, the cube six 64x64 faces, no misc flag). "Yes" means any one was accepted.

| Required at 11_0 | Formats | Default miniport | Default + 4x opt-in | Every bit | Every bit + 4x opt-in |
| --- | --- | --- | --- | --- | --- |
| Format Support: `CheckFormatSupport` answers, or a Texture2D size query accepts | 103 | 24 | 27 | 24 | 27 |
| Texture2D: some size query accepts it | 114 | 24 | 24 | 24 | 24 |
| Texture1D: some size query accepts it | 77 | 1 | 1 | 1 | 1 |
| Texture3D: some size query accepts it | 88 | 0 | 0 | 0 | 0 |
| TextureCube: some size query accepts it | 98 | **0** | **0** | 1 | 1 |
| Shader sample: a Texture2D size query with a shader-resource bind accepts it | 58 | 16 | 16 | 16 | 16 |
| Shader sample: `CheckFormatSupport` says `SHADER_SAMPLE` | 58 | 12 | 12 | 12 | 12 |
| Render target: `CheckFormatSupport` says `RENDERTARGET` | 51 | 9 | 12 | 9 | 12 |
| Render target: the size query with the render-target bind | 51 | 9 | 9 | 9 | 9 |
| Blendable: `CheckFormatSupport` says `BLENDABLE` | 32 | 9 | 9 | 9 | 9 |
| Depth/stencil: the size query with the depth-stencil bind | 4 | 4 | 4 | 4 | 4 |
| 4x MSAA render target: 4x quality levels above 0 | 50 | 0 | 8 | 0 | 8 |
| 8x MSAA render target: 8x quality levels above 0 | 47 | 0 | 0 | 0 | 0 |
| Other sample count render target: quality levels at any count from 2 to 32 but 4 and 8 | 1 | 0 | 0 | 0 | 0 |
| MSAA load: `CheckFormatSupport` says `MULTISAMPLE_LOAD` | 53 | 0 | 0 | 0 | 0 |

- **No cube texture with the default miniport.** The only cube any query accepts is `R16G16B16A16_FLOAT`, and only with
  all bits: the size query refuses every cube that does not pass the tiled array layout
  (`osvgpu_try_tiled_array_layout`), which for a cube needs the miniport's `OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE`
  (`OSVGPU_INTERNAL_FP16_CUBE_STORAGE`, default 0). The Direct3D 11 level table gives feature levels 10_0 and 10_1 a
  maximum cube map dimension of 8192, and the driver offers both. Card #320.
- **Texture1D** is `R32G32B32A32_FLOAT` alone. **No Texture3D** is accepted.
- One format's Texture2D answers changed since #281's run, with all bits: `BC1_UNORM` is now also accepted as an
  immutable texture with data.
- **With the default miniport, the required render-target formats it answers are nine:** RGBA16_FLOAT, RG32_FLOAT, RGB10A2_UNORM,
  RGBA8 and BGRA8 (UNORM and sRGB), R8_UNORM and A8_UNORM. The three the 4x opt-in adds in that row (RGBA8 UINT, SNORM
  and SINT) are answered only so that the runtime creates a 4x test device (card #155); no such texture is made.
- **The two kinds of answer disagree.** With the default miniport (and with every bit) these are accepted by a size query while `CheckFormatSupport`
  answers 0: RGBA32_FLOAT, BGRX8 (UNORM and sRGB) and BC3_UNORM_SRGB (and, as one would expect for storage formats,
  the typeless and depth ones). BGRX8, RGBA32_FLOAT and the BC1 and BC3 formats are taken only with creation data (or,
  for RGBA32_FLOAT, as a staging texture, which this measurement did not ask for).
- No size query accepted: the three-component 32-bit formats, every integer, SNORM and 16-bit UNORM colour format,
  R32_FLOAT, R16_FLOAT and R16G16_FLOAT, R11G11B10_FLOAT, BC2, BC4, BC5, BC6H, BC7, the packed 16-bit and video
  formats, and the 10-bit XR format (the list is not complete here). The card's evidence lists every format by name,
  met and missing, per row.

**Columns of the format page not measured:** `ld`, comparison and gather sampling, mips and their generation, every
UAV column, CPU locking, multisample resolve, scan-out, casting, video, sharing; and, with no format required in them,
1-bit mono filtering, output merger logic ops and tiled resources. (The #375 section below gives the requirement counts and measurement methods. The four buffer columns are in the next section.)

## The buffer columns of the format page (card #336, one piece, 2026-12-01)

Measured at `15ac7da9` with the Makefile's default switches. CPU only, under Wine: nothing ran on a GPU or guest, and no
Windows runtime was involved. The required formats are from #304's saved parse of the format page (page SHA-256 above);
the page itself was not fetched again. A default driver hands the runtime the 10.0 and 10.1 tables, not this one
(`OSVGPU_INTERNAL_D3D11_DDI`); their view size queries give the same 34 (measured in the review of #336).

| Column of the format page | Required at 11_0 | Accepted | What was asked |
| --- | --- | --- | --- |
| Buffer | 44 formats, and an `UNKNOWN` row | 34 of the 44 | The 11.0 table's size query for a shader-resource view of four elements of a 64 KiB buffer, in that format |
| Input Assembler Vertex Buffer | 44 | 42 | `osvgpu_vertex_format_bytes`, the element size the shared draw validator asks for |
| Input Assembler Index Buffer | 2 | 2 | The 11.0 table's `IaSetIndexBuffer`, offset 0 |
| Stream Output Buffer | 12 | 0 | The 11.0 table's slots (below) |

- **Buffer.** This note reads the column as a typed view of a buffer; the saved parse has no definition of it. The
  `UNKNOWN` row, a buffer with no format, was not measured (a typed view in `UNKNOWN` is refused). Missing:
  `R32G32B32_FLOAT`, `_UINT` and `_SINT`, `R16G16B16A16_UNORM` and `_SNORM`, `R16G16_UNORM` and `_SNORM`, `R16_UNORM`
  and `_SNORM`, `B8G8R8X8_UNORM`. The accepted ones are the rows of `osvgpu_texel_formats` (`include/osvgpu/texture.h`).
- **Vertex buffer.** Missing: `B8G8R8A8_UNORM` and `B8G8R8X8_UNORM`. **The user-mode driver does not check vertex
  formats:** `osvgpu_calc_layout` refuses only `UNKNOWN`, and the DLL does not link the validator. By reading, an input
  layout with either format is accepted and the miniport's `osvgpu_draw_validate` then refuses the draw; no such draw
  was run (card #350). The 42 accepted formats are the set `test_vertex_formats` (`tests/test_draw.c`, part of
  `make test`) pins over all 256 format numbers, with each one's hardware attribute word; it passed on this tree. Each
  element size equals the page's bits per element.
  **Changed since (card #350, 2026-12-01, offline):** the validator and encoder accept both, so the same test now pins
  all 44; the row above is the measurement before that. `src/draw.c` builds both attribute words with
  `SWAP_R_AND_B` (bit 31 of `SET_VERTEX_ATTRIBUTE_A`, `clc997.h`). The choice of widths follows Mesa 26.3.0's vertex
  table (`src/nouveau/vulkan/nvk_format.c`, `nvk_vf_formats`): `B8G8R8A8_UNORM` is `R8_G8_B8_A8` with the swap.
  That table has no `X` format. `B8G8R8X8_UNORM` is given the entry Mesa uses for `B8G8R8_UNORM`, `R8_G8_B8` with
  the swap, so the `X` byte is not fetched and alpha is the component the format lacks. That a missing alpha reads
  as one is the Vulkan rule that table serves; it was not read from the class header and **has not run on a GPU**.
  The element stays 4 bytes in the draw's bounds check. The change is in default builds, in the shared validator and
  encoder; no miniport source file reads a draw's attribute formats itself. Whether the 10.x levels require the two
  formats was not read. The guest read-back is card #363; its result is in the last section.
- **Index buffer.** `R16_UINT` and `R32_UINT`, and no other format on the page.
- **Stream output.** With the default switches the 11.0 table has no `CalcPrivateGeometryShaderWithStreamOutput`,
  `CreateGeometryShaderWithStreamOutput` or `DrawAuto`. It does have `SoSetTargets`, which stores the buffers, and
  `src/um/osvgpu_umd_shader.inc` has callbacks that check stream-output declarations but are put in no table. With
  `OSVGPU_INTERNAL_D3D11_DDI=1`, #316's stubs fill the three empty slots (read in `osvgpu_umd_d3d11_stubs.inc`, not
  built here). No format can be captured.
- **Nothing the page marks optional or disallowed was accepted** in the three measured columns.
- The answers for all 115 formats were the same with no feature bits, with the default miniport's words as #304
  measured them, and with all bits.
- **Controls:** an index buffer bind of a buffer without the index bind flag was refused, and so was a view that starts
  past the buffer's end.
- **An accepted query or binding is not a view that was created and read, or a draw.**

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
| Max cube map dimension 16384 | The same limit; cubes are RGBA16_FLOAT only, and none with the default miniport (above) | Not met |
| Max volume extent 2048 | No `Texture3D` can be created (#216) | Not met |
| Max anisotropy 16 | The sampler packet has ratios 1, 2, 4, 6, 8, 10, 12 and 16 (`osvgpu_aniso_packet_mode`) | Partly |
| Input slots 32 | 32 vertex buffer slots; an input element's slot must be below 32 | Met |
| Simultaneous render targets 8 | Eight slots (`render_targets`); which formats and states work with several targets was not checked | Partly |
| Occlusion queries | `osvgpu_create_query` takes event queries only | Not met |
| Mirror once | Sampler address mode 5 (card #68, compared natively then) | Met |
| Alpha-to-coverage | A default build drops every draw whose blend state asks for it (`OSVGPU_INTERNAL_ALPHA_COVERAGE_1X` is 0). The switch's path takes one RGBA8 target and only some draws (#351) | Not met |
| Separate alpha blend | The draw packet carries the alpha operation and factors apart from the colour ones, and the encoder writes both (#351) | Met |
| Independent write masks | Each target's mask reaches the packet and the encoder, in the draws with several targets that `osvgpu_prepare_draw` takes (#351) | Met for those draws |
| Overlapping vertex elements | The input layout, the draw validator and the vertex state encoder take two elements at one offset, or half over each other (#351) | Met |
| Instancing | Per-instance elements with step rates 0, 1 and 3 are taken, with bounds by the last record read (#351) | Met |
| Non-power-of-two textures, unconditionally | A 2D size query answers 65x63 and 33x17 as it answers 64x64 (#351). Sampling them was not run for this | Met for the 2D size query |
| Logic operations (output merger) | Optional at 11_0 in this table | Nothing required |
| Typed UAV loads (3 formats, more optional) | No UAV can be used: the output-merger bind rejects any (#285), and the compute slots are filled only under a private test qualification (#279) (#351) | Not met |
| UAV-only rendering with a forced sample count up to 8 | The same: no UAV (#351) | Not met |
| Max texture repeat (16384), primitive count and vertex index (2^32 - 1) | Not checked. Read only: the draw packet's counts are 32 bits, and the validator refuses a vertex or instance range that ends past 2^32 - 1 | Not checked |
| Target-independent rasterization (on which the page's two tables disagree, above) | | Not checked |

Several of the rows marked not met are also **feature level 10 requirements** in the same table: geometry shaders,
stream out, occlusion queries, 3D textures (maximum volume extent 2048) and BC4/BC5 at 10_0 and 10_1, and cube map
arrays at 10_1. The format requirements of feature level 10 are on separate pages, not read. The driver offers 10_0
and 10_1 today.

## Not in these pieces

The `ps_5_0` `Texture2DMS` load and size evidence the card names: those cases need an 11_0 device, and none can be
created (#282). The format columns not measured, the rows still "not checked" and the rest of Microsoft's documentation.
The rest is card #365. (The switches of release and trial packages: the last section.)

## The release 2026.11.30.6000 and cube maps (card #320, first piece, 2026-12-01)

**Offline: no GPU, guest or Windows runtime. Nothing in the driver changed.** Only cube maps, only this one release (the
one on base `b0004`); no other package or trial was looked at.

**What it was built from.** The records kept with base `b0004` (workspace
`tmp/qualification-queue/goal5/base-b0004/`) name source `46ba44cd3d35651d22526c5c0363352f3d9b4fe6`, and `release.sh`
runs the package target without naming a feature switch. In `package-build.log` the miniport's three compile lines
carry `OSVGPU_INTERNAL_FP16_CUBE_STORAGE=0` (and `OSVGPU_INTERNAL_FULL_CUBE_BACKING=0`).

**What that source answers** (run again from `git archive` of that commit; the shipped binaries were not run):

- Miniport: its `test-wddm-c6-callbacks`, default switches, gives `features` `0x80010d7d`, `reserved` `0x00000001`,
  `features3` `0x01000000`. The FP16 cube bit, `0x4000`, is clear.
- User-mode driver: a throwaway program, built with that source's compile line for the user-mode DLL (its 22 `-D`
  options are those of the line in `package-build.log`), asked the Direct3D 10 resource size query, which the 10.0 and
  10.1 tables share, about 64x64 cubes with those words. For DXGI format numbers 0 to 132, with one level and with
  seven, six queries each (shader resource, render target, depth-stencil, both of the first two, shader resource with
  data in default and in immutable usage), 1596 queries: **no cube was accepted.** The same run accepted a 2D texture
  for 21 formats. With `0x4000` added to `features`, one format got an accepted cube: 10, `R16G16B16A16_FLOAT`.

So, as far as these replays of its source show, the release refuses every one of those cubes. #304 found the same of
the defaults at `62defb84` (above). What a Windows application sees from this was not run.

**`OSVGPU_INTERNAL_FP16_CUBE_STORAGE=1` alone would not give a cube that can be drawn with** (this part is the handed-in
base, `fbcfa67d`):

- Run: for a 64x64 one-level `R16G16B16A16_FLOAT` cube allocation, none of 1300 views (view formats 0 to 255 and the
  four named view markers, `first` 0, five `count` values) makes `osvgpu_resource_view_header` produce a texture
  header. That function is what the shared draw validator, which the miniport runs, uses for every view of the draw's
  texture table (the grass pool builder, off by default, makes two more headers with other functions, neither for an
  FP16 cube). A header
  function for such a cube, `osvgpu_fp16_cube_texture_header`, is in `texture.h` and takes the same record, but
  nothing in the tree calls it. (The Vulkan path, `sampled_texture_header` in `draw.c`, behind its SPIR-V switches, does make
  headers for `R8G8B8A8_UNORM` cubes and volumes, with `osvgpu_spatial_mip_texture_header`; the Direct3D draw's
  texture table does not go through it, and it takes no FP16 allocation.)
- Read: the user-mode driver drops a draw when any view is bound in a slot the pixel shader samples as a cube
  (`osvgpu_draw_bound_cube`, `osvgpu_umd_draw.inc`; `test_umd_draw` has cases). Since card #360 it does so only with
  a miniport that does not store FP16 cubes (last section).

**What a drawn cube needs, from reading the code** (not a design, and not tried):

1. A cube view in the draw's texture table (`texture.h`), which the validator and so the miniport accept for a cube
   allocation only, for a shader slot compiled as a cube and no other. The miniport's allocation check already takes
   the FP16 cube allocation under its switch (`wddm.c`).
2. The user-mode driver sends that view in place of dropping the draw. `compile_cube` already reports which slots are
   cubes; which cube operations it takes was not checked here (#331 has a reading).
3. A guest run of `R16G16B16A16_FLOAT` cubes against WARP before the storage switch is turned on by default.
4. Other formats: the size query refuses any other cube outright (`osvgpu_umd_stub.c`), so their uploads, views and
   draws have not been tried through it. Which formats feature level 10 requires of cubes was not listed here.

## Which switches release and trial packages use (card #321, one piece, 2026-12-01)

**Neither packaging rule sets a feature switch.** `wddm-trial-package` builds with `wddm-package`, and `wddm-release`
(`tools/package_wddm_release.py`) runs `release-build-flags` and then `wddm-package` from a clean export of the
checked-out revision. `wddm-package` builds the miniport, the user-mode driver **and the Vulkan driver**
(`osvgpu-vulkan-icd.dll`, signed into every package). Each switch is the Makefile's default of the source built,
unless the caller's command line or environment sets it.

**Run:** `make wddm-release` three times from a clean checkout of `57e9278e` with the sprint's dependency paths and the
repository's test keys (the script is in the card's evidence). All three completed.

- **Nothing set.** `BUILD-FLAGS` has two lists. `[SYS]` (miniport), 71 lines: `OSVGPU_INTERNAL_VULKAN_BUFFER_COPY`,
  `OSVGPU_INTERNAL_BC3_SAMPLE` and `OSVGPU_INTERNAL_BC1_SRGB_SAMPLE` at 1, the other 68 at 0. `[UMD]` (user-mode
  driver), 23 lines: the two BC switches, `OSVGPU_ENABLE_D3D10_CLEAR` and `OSVGPU_EXPERIMENTAL_D3D10_1` at 1, 18 at 0,
  and the interface version, `OSVGPU_D3D_UMD_INTERFACE_VERSION=0xB003`. The three miniport switches at 1 are the ones
  the table above names as setting feature bits.
- **`OSVGPU_INTERNAL_D3D9_HAL=1` on the command line and `OSVGPU_INTERNAL_BC3_MIP_SAMPLE=1` only in the
  environment:** both reached the build, and `BUILD-FLAGS` differs from the first run in exactly those two names, in
  both lists.
- **`OSVGPU_INTERNAL_VULKAN_COMPUTE_STORAGE=1` and `OSVGPU_INTERNAL_VULKAN_GDI_PRESENT=1` only in the
  environment:** `BUILD-FLAGS` is **byte-identical** to the first run's, and no file in the archive holds either name.
  The Vulkan driver did change: its compile line has `OSVGPU_INTERNAL_VULKAN_COMPUTE_STORAGE=1`,
  `-DOSVGPU_INTERNAL_VULKAN_GDI_PRESENT` and `-ldwmapi`, it imports `dwmapi.dll` (the first run's does not), and its
  `.text` section is `0x87410` bytes instead of `0x825c0`.

**So a switch left in the builder's environment changes a release, and `BUILD-FLAGS` does not show every such change.**
It records the miniport's and the user-mode driver's switch lists, not the Vulkan driver's own switches. Of the other
switches in the Vulkan driver's recipe, `OSVGPU_VULKAN_TEST_COMPUTE` (set from `OSVGPU_INTERNAL_SPIRV_COMPUTE`),
`OSVGPU_INTERNAL_SUBGROUP_BASIC` and `OSVGPU_INTERNAL_POINT_LIST` follow switches that `[SYS]` records, and
`OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY` is always defined; the trial-only fault switch (below) is not recorded. A
raw flag variable of that recipe is open too (one tried): with `VULKAN_ICD_PRESENT_FLAGS=-DOSVGPU_REVIEW_PROBE` in the
environment, a dry run shows that define on the Vulkan driver's compile line.

**What the rules do refuse** (each tried with `make wddm-release` on `57e9278e`; none made an archive):

- a recorded switch with a value other than 0 or 1 (`OSVGPU_INTERNAL_D3D9_HAL=2`: "must be 0 or 1 for release
  provenance");
- `WDDM_CFLAGS` or `WDDM_DEBUG_CFLAGS` given on the command line ("Release provenance requires the named SYS feature
  switches"; the same rule names `WDDM_DEBUG_LINK`, not tried);
- the trial-only fault switch `OSVGPU_TRIAL_IDLE_FAULTS=1` ("requires only the wddm-trial-package goal"). A **trial**
  package accepts it, also from the environment: a dry run of `wddm-trial-package` shows
  `-DOSVGPU_TRIAL_IDLE_FAULTS` on one command line.

A recorded switch set to 0 or 1 passes, wherever it is set.

**Records.** A release archive carries `BUILD-FLAGS`, with the limit above. A trial package made with
`wddm-trial-package` has no such file; its record is whatever the building script keeps. The sprint's trial scripts
keep the make output, and newer ones the make arguments they were given. The compile lines do not carry every switch
as a `-D` of its own: `OSVGPU_KMD_SYMBOLS` is never one, the interface version goes in as
`D3D_UMD_INTERFACE_VERSION`, and `OSVGPU_INTERNAL_VULKAN_GDI_PRESENT` leaves nothing when it is off.

**Base `b0004`'s release driver 2026.11.30.6000** was made with `wddm-trial-package` from `46ba44cd`, with no switch
in the build script's command line (the section above, and `qualification-queue/goal5/base-b0004`). At that commit
`OSVGPU_INTERNAL_BC3_SAMPLE` and `OSVGPU_INTERNAL_BC1_SRGB_SAMPLE` still defaulted to 0, and its compile lines show 0.
Each commit's own `test-wddm-c6-callbacks`, default switches, gives:

| Source | `features` | `reserved` | `features3` | Bits set |
| --- | --- | --- | --- | --- |
| `46ba44cd` (release 6000's source) | `0x80010d7d` | `0x00000001` | `0x01000000` | 13 |
| `46ba44cd` with the two BC switches at 1 | `0x80012dfd` | `0x00000001` | `0x01000000` | 15 |
| `57e9278e` | `0x80012dfd` | `0x00000001` | `0x2d000000` | 18 |

So **release 6000's source sets five fewer bits than `57e9278e`**: the BC3 and BC1 sRGB sample bits (`0x80` and
`0x2000` of `features`), which the two switches set, and three copy bits of `features3` that its source does not set
with them on either: `COLOR_LEVEL_COPY` (`0x04000000`), `BGRX_COLOR_COPY` (`0x08000000`) and `BGRX_LEVEL_COPY`
(`0x20000000`). **The format table above does not describe release 6000.** Which of its answers differ there was not
measured (the section above looked at cube maps only). These are replays of the source; the release's binaries were
not run.

**Not checked:** packages other than these (earlier release directories, packages built by hand), the environment of
past builds beyond what their logs show, and what the Vulkan driver does with those switches on.

## A cube view in the draw table, behind the storage switch (card #335, one piece, 2026-12-01)

**Offline only: no GPU, guest or Windows runtime.** Item 1 of "what a drawn cube needs" above, the miniport and
validator side. The user-mode driver does not send the view and still drops such draws (#360), and the size query is
unchanged.

**One correction to that item.** "The miniport's allocation check already takes the FP16 cube allocation under its
switch" is true of `CreateAllocation` only. The textured `Render` refused every FP16 tiled array in a draw's list, with
the switch on too.

**What changed**, in effect only with `OSVGPU_INTERNAL_FP16_CUBE_STORAGE=1`:

- `OSVGPU_TEXTURE_FP16_CUBE_VIEW` in a draw's texture table; `first` and `count` are the mip range.
  `osvgpu_resource_view_header` makes its header with `osvgpu_fp16_cube_texture_header`, which takes only a six-face
  FP16 tiled array with square faces of at most 512 texels. Six faces take at most five mip levels (an array has at most
  32 subresources). Only the pixel stage may bind the view.
- The miniport's rule for an FP16 tiled array in the list of a textured, indexed or textured MRT draw (one function; the
  render path of draws without a texture table is not changed): it must
  not be the tiled backing, must not be marked as written, and a bound pixel slot must name it through the cube view.
  An unbound slot's allocation index and view count for nothing, and the rule never indexes with them. The shared
  validator then checks every bound slot as before.

Neither the validator nor the miniport can see whether the shader samples that slot as a cube: the packet does not say.
Only the user-mode driver can keep the two in step (#360). What the GPU does with a cube header under another kind of
sample instruction is not known.

**Checks.** `test-wddm-c6-callbacks` through the miniport's whole textured `Render`. With the switch on: pixel slots 0,
7 and 127 (7 and 127 each with five values in the unbound slot 0 index), and a narrowed mip range are accepted, and the
pool's header names the cube's address, the cube texture type and the mip range. Refused: a written cube; the vertex
stage; the plain and the array view; an unbound slot that holds the cube's index and view; five bad mip ranges; a cube
view of a 2D texture and of six RGBA8 faces; and beside the good pixel binding, a second cube view on a buffer, a second
plain view of the cube and a vertex-stage cube view. With the switch off every cube draw is refused, and so is the view
on an ordinary texture. `test_texture` (switch off) shows that a record the cube header function takes gets no header
through the view. Six changes that each take out one rule fail these tests: the write check, the binding rule, the
bound-slot test, the pixel-stage rule, and the switch in the miniport and in the header.

**With the switch off** the answers are the same by reading the code, but the miniport is not byte for byte the same.
Built twice from the base and once from this change, at one source path: the user-mode DLL's code and data sections
match the base (its export section differs between the two base builds too). The miniport's code differs: the added
view format compare of the pixel-stage rule, and the FP16 and BGRA refusals now written as two conditions.

**Not done:** the user-mode driver's side (#360), any GPU or guest run (nothing has shown that this header samples the
right texels), cube arrays, vertex-stage cube views, other formats.

## Level table rows that were "not checked" (card #351, one piece, 2026-12-01)

**Offline, CPU only, under Wine: nothing ran on a GPU or guest, no Windows runtime was involved, and no draw was
submitted.** The driver is unchanged. Base `6100b175`. The required values are those of #281's saved parse of the
Direct3D 11 table (the page SHA-256 under Sources); the page was not fetched again.

**How.** A throwaway program (in the card's evidence) compiled the user-mode driver with the Makefile's default
switches, linked `src/draw.c`, built the D3D11 table with `osvgpu_init_11_table` and gave it the default miniport's
feature words (above). `Met` here is that run together with a reading of the path to the miniport's encoder. It is not a
pixel. It asked the 11.0 table; a default driver hands the runtime the 10.0 and 10.1 tables.

- **Separate alpha blend.** A state with colour `SRC_ALPHA`, `INV_SRC_ALPHA`, add, and alpha `ONE`, `ZERO`, max, made
  and bound through the table: the user-mode driver's packet function (`osvgpu_blend_packet`) gives those six values,
  and `osvgpu_encode_c997_blend_equation` writes the colour three and the alpha three as separate words.
  `test_target_blend_equation` (`tests/test_draw.c`) pins the encoder with differing values.
- **Independent write masks.** Masks 1 to 8 on the eight targets: with `IndependentBlendEnable` each target's packet has
  its own, without it all have target 0's. `build_mrt_state` (`draw.c`) hands each target's mask to the attachment
  encoder; `test_color_attachments` and `test_mrt_draw` cover that side. **Which draws with several targets are taken
  at all** is narrower than Direct3D's: by reading `osvgpu_prepare_draw`, for one, every further target must have target
  0's size and a single level.
- **Alpha-to-coverage.** With the default build, a state with it is refused by the packet function and by the draw
  profile check, which `osvgpu_prepare_draw`, the builder of the D3D10/11 draw packets, makes before it builds one (by
  reading), with the default words and with every feature bit; the same state without it passes both. With the program built with `OSVGPU_INTERNAL_ALPHA_COVERAGE_1X=1` both pass when the coverage feature bit
  (`0x08000000`) is set, and refuse with the default words, which lack it. By reading, a miniport built with the switch
  sets that bit, and a default one neither sets it nor accepts the draw flag. The switch's path asks for one RGBA8
  target that is not 4x, a triangle list or strip and solid fill (`osvgpu_blend_packet`), and has further refusals
  elsewhere.
- **Overlapping vertex elements.** Two `R32G32B32A32_FLOAT` elements of one slot at offsets 0 and 0, and 0 and 8: the
  table makes the layout (control: a layout naming input slot 32 is refused). `osvgpu_draw_validate` accepts
  `test_draw`'s fixture with its second attribute moved to those offsets, and `osvgpu_encode_c997_vertex_state` encodes
  it.
- **Instancing.** The table makes a per-instance layout with step rates 0, 1 and 3. For three instances from base
  instance 1, two 16-byte attributes in 32-byte records: with step 1 the last record read is 3, and the validator and
  the vertex state encoder accept a 128-byte buffer and refuse 127 and 64 bytes; with steps 0 and 3 it is record 1, and
  64 bytes are accepted. What the hardware does with a step of 0 was not checked.
- **Non-power-of-two.** For DXGI format numbers 1 to 132, four binds (shader resource, render target, both,
  depth-stencil), with one level and with a full chain, a 2D size query without data, default usage: 65x63 and 33x17
  were each answered as 64x64 was, with the default words and with all bits (39 one-level and 9 full-chain 64x64
  queries accepted; no answer differed). Control: the same query tells 64x64 (accepted) from 8193x63 (refused). Other
  shapes, creation with data, and sampling (any address mode, any level) were not asked.
- **UAV rows.** Not run: `osvgpu_set_render_targets_11` rejects a UAV bind that names any view, and the compute stage's
  slots are filled only when the device has the private compute qualification (`qualify_compute_prepare`).

## `B8G8R8A8_UNORM` and `B8G8R8X8_UNORM` vertex elements on a guest (card #363, 2026-12-01)

**Both read as WARP reads them, in one run.** Trial 2026.11.30.6420: `76efab02`, which has #350's merge `97283555`,
plus this card's probe and its build rule (staged tree `44e36df4`; the driver sources are `76efab02`'s), default
switches. c04, round r0009, one boot after the install boot. `tests/test_d3d11_bgra_vertex.cpp` was run first on WARP
alone (6 of 6 pictures as expected), then once on the vGPU and WARP.

It fills a 64x64 `R8G8B8A8_UNORM` target with 128 triangles. Each triangle's three vertices hold one four-byte value of
its own, with four different bytes, except that in a `B8G8R8X8` element the fourth byte is `0x40`, and `0x00` or `0xFF`
on every sixteenth triangle and the one after it. Each format is drawn from a colour stream of its own (stride 4, a
1,536-byte buffer that ends on the last element's last byte) and interleaved after the position (stride 12).
`R8G8B8A8_UNORM` is the control.

| Format | Both layouts: pixels equal to WARP | Pixels off the diagonals equal to the expected colour | Example: stored bytes, read as R, G, B, A |
| --- | --- | --- | --- |
| `R8G8B8A8_UNORM` | 4096 of 4096 | 3584 of 3584 | `0b 54 c9 93` reads `0b 54 c9 93` |
| `B8G8R8A8_UNORM` | 4096 of 4096 | 3584 of 3584 | `0b 54 c9 93` reads `c9 54 0b 93` |
| `B8G8R8X8_UNORM` | 4096 of 4096 | 3584 of 3584; alpha is 255 in all 4096 | `0b 54 c9 00` reads `c9 54 0b ff` |

So red and blue are swapped as Direct3D defines, and the missing alpha of the `X` format reads as one, whatever the
`X` byte holds. Both WARP and the vGPU answer `CheckFormatSupport` for all three formats with the vertex-buffer bit.

**Host.** `journalctl -k` from 18:47:55 to 18:53:00 has 64 lines (header not counted; other slots' lines among them)
and no Xid; the control window 2026-11-30 16:25:00 to 16:26:00 has 3016 lines and one Xid 31. A live `journalctl -k -f`
watch ran in both boots. No bugcheck, dump, display event 4101 or application fault in the guest after either probe
run. Three starts: the first after reset 57 ended during boot (18:48:09 to 18:48:15); the script saw the domain off,
waited at most 30 s for the first `child start` command to return, and started a second one at 18:48:45, which came up;
the measurement boot's one start at 18:50:28 came up. c04 was reset before and after (resets 57 and 58) and is shut off
(`virsh domstate`).

**Limits.** One run. `vs_4_0` with a `float4` input, non-indexed triangle lists, per-vertex data, buffers at offset 0.
Not run: indexed or instanced draws, element offsets other than 0 and 8, nonzero stream offsets, a stream that ends on a
page boundary or past the buffer (the probe's own-stream buffer is not a whole number of pages), stream output, and
feature level 11_0. A right picture does not show how many bytes the hardware fetched for the `X` format's element.


## The user-mode driver sends the cube view (card #360, one piece, 2026-12-01)

**Offline only: no GPU, guest or Windows runtime.** Item 2 of "what a drawn cube needs", the user-mode driver's side.

**In effect only with a miniport that reports `OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE`**, which one built with
`OSVGPU_INTERNAL_FP16_CUBE_STORAGE=1` does (the default is 0). The user-mode driver has no switch of its own. With any
other miniport a bound cube still drops the draw, as before.

**Change** (`osvgpu_umd_draw.inc`). With that bit, a view bound in a slot the pixel shader samples as a cube no longer
drops the draw at once. The texture table sends `OSVGPU_TEXTURE_FP16_CUBE_VIEW` with the view's mip range for it, if
`osvgpu_fp16_cube_texture_header`, the header rule the miniport uses, takes the resource and that range
(`osvgpu_cube_view_supported`, asked at a stand-in address). Otherwise the draw is dropped, as it is for a view in a
cube slot of the vertex stage, and for a resource whose minimum LOD is above the view's first mip, which the cube view
cannot say. A cube bound in a slot the shader does not sample as a cube is dropped as before, by the array rule. So a
cube view goes to cube slots only, which neither the packet nor the miniport can check (#335, above). The draw cannot
write the cube it samples: the driver makes a view of an FP16 tiled array only where shader resource is the resource's
one bind.

**Checks** (`tests/test_umd_draw.c`, `test_tutorial07_draw`; compiled shader metadata is given, not compiled). An 8x8
cube of four mips viewed from its second: the indexed draw goes out with the cube view at pixel `t0`, and at `t0` and
`t127`, the cube listed once as read only. Dropped, with nothing submitted: a 2D view in a cube slot; the cube in a
slot not sampled as a cube; a minimum LOD above the first mip (with a `ps_5_0` token, for which the driver clamps 2D
views); a mip range past the cube's; a second cube slot with a 2D view; the cube in a vertex shader's cube slot; and
the same cube with a miniport without the bit. The test is also built with the switch
(`OSVGPU_INTERNAL_FP16_CUBE_STORAGE=1`, which its rule now passes on): there the shared draw preparation the miniport
runs accepts the packet, and in the default build it refuses it.

**Not shown:** any pixel, so also not that the header samples the right texels (as under #335); uploads into the cube;
which cube reads the compiler takes (unchanged: #331, and card #360's item 3); the miniport's own checks on this packet
(`test-wddm-c6-callbacks` builds its own packets); textured MRT and non-indexed draws with a cube, which go through
the same table but were not run; a geometry shader beside a cube (a default build drops geometry draws).

## Remaining requirements and native measurement plan (card #375)

This pass covers current source after the Vulkan release argument-recording merge. The earlier tables
retain their original source pins. No driver capabilities are changed.

### Format requirements versus runtime answers

The counts below are mandatory cells in the three Microsoft tables, including the UNKNOWN row when
it carries a requirement. The extraction found 109 format sections each at 10_0 and 10_1 and 115 at
11_0. The evidence retains optional, dependent and disallowed cells separately. Video rows are
included because the pages include them. Their presence does not establish that the current display
driver exposes a video device. [10_0 format table](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/format-support-for-direct3d-feature-level-10-0-hardware) · [10_1 format table](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/format-support-for-direct3d-feature-level-10-1-hardware) · [11_0 format table](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/format-support-for-direct3d-11-0-feature-level-hardware)

The probe's `--formats-10-0`, `--formats-10-1` and `--formats-11-0` modes request one exact feature
level and emit both HRESULTs and raw bit fields for IDs 0–132. Run with the selected vGPU and again
with `--warp`. `ID3D11Device::CheckFormatSupport` returns the `D3D11_FORMAT_SUPPORT_*` mask.
For the support2 rows use `ID3D11Device::CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2)`
with `D3D11_FEATURE_DATA_FORMAT_SUPPORT2::InFormat` set and read `OutFormatSupport2`.
Count each mask only on its own successful HRESULT. A clear bit on success is unadvertised.
A failed query leaves its mask unavailable. The retained #386 comparison lacks absolute
support2 masks, so those cells still need the original successful masks or a new capture. The runtime can synthesize support
from feature level and other inputs. In current source `osvgpu_check_format_support` writes only
sample, render target, blendable and qualification-only multisample render-target bits. Its
output alone cannot answer the columns below. The functional checks describe the separate
evidence required before counting a format as working. [Format flags](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_format_support) · [Format support 2 flags](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_format_support2)

| Column | Required 10_0 / 10_1 / 11_0 | Announcement and functional evidence |
| --- | --- | --- |
| Shader load | 78 / 78 / 82 | `SHADER_LOAD`. Create the legal SRV and read indexed known texels into a staging result. Test UINT/SINT/float paths and a control with a different value. |
| Comparison sample | 4 / 4 / 4 | `SHADER_SAMPLE_COMPARISON`. Use a depth SRV and compare above and below the same depth with both point and filtered controls. The UMD sampler has a special scene-shadow path awaiting per-format evidence. |
| Gather and comparison gather | 0 / 18 / 58 and 0 / 0 / 4 | `SHADER_GATHER` and `SHADER_GATHER_COMPARISON`. Verify four lanes against four distinct texels or depth comparisons. A successful ordinary sample supplies no gather evidence. |
| Mip and autogen | 94 / 94 / 100 and 28 / 28 / 28 | `MIP` and `MIP_AUTOGEN`. Upload a different pattern per level and read explicit LODs, then run autogen with legal SRV and render-target bindings and compare generated lower levels. `osvgpu_generate_mips_untimed` is restricted to eligible RGBA8 storage and layout. |
| Typed UAV view, load and store | 0 / 0 / 50, 0 / 0 / 3, 0 / 0 / 50 | `TYPED_UNORDERED_ACCESS_VIEW` plus support2 `UAV_TYPED_LOAD` and `UAV_TYPED_STORE`. Prove view creation, bind, and independent read/write results. The output-merger callback rejects UAV binds, and the compute path is qualification-gated. |
| Raw and structured UAV/SRV | 0 / 0 / 1 each | At 11_0 the raw requirement is on `DXGI_FORMAT_R32_TYPELESS` (39) and the structured requirement is on `DXGI_FORMAT_UNKNOWN` (0). The raw cell at 0 is disallowed. There is no dedicated format bit for either row. Use the buffer probes below. |
| UAV atomic add, bitwise, compare store/exchange, exchange, signed and unsigned min/max | 0 / 0 / 2 each except exchange 0 / 0 / 3 | `UAV_ATOMIC_ADD`, `UAV_ATOMIC_BITWISE_OPS`, `UAV_ATOMIC_COMPARE_STORE_OR_COMPARE_EXCHANGE`, `UAV_ATOMIC_EXCHANGE`, `UAV_ATOMIC_SIGNED_MIN_OR_MAX` and `UAV_ATOMIC_UNSIGNED_MIN_OR_MAX` in support2, scored independently. Check the original value returned where the intrinsic returns one and the final memory value. Use negative operands for the signed/unsigned distinction and match/mismatch controls for comparison. |
| CPU locking | 108 / 108 / 114 | `CPU_LOCKABLE`. Map and unmap legal staging or dynamic resources with the appropriate CPU flags, check row pitch and known bytes. A staging map does not prove a default allocation can be mapped. |
| MSAA resolve | 30 / 30 / 30 | `MULTISAMPLE_RESOLVE` and nonzero quality for the queried count. Resolve distinguishable samples and read back color. The UMD resolve callback needs the private 4x qualification and matching restricted source/destination shapes. |
| Display scan-out | 7 / 7 / 7 | `DISPLAY`, output mode enumeration and real presentation with displayed pixels. Match the output to the adapter and record mode, swap chain and desktop format. Scan-out is not equivalent to render-target creation. |
| Cast within layout and fully typed back-buffer cast | 85 / 85 / 91 and 0 / 0 / 6 | `CAST_WITHIN_BIT_LAYOUT` covers the typeless family case. Upload known bits to typeless storage and verify legal typed views interpret them as expected. For fully typed back buffers there is no D3D11 per-format API flag. Obtain the actual swap-chain buffer with `GetBuffer`, create a permitted alternate typed view such as an sRGB RTV on an RGBA8 UNORM back buffer, and verify the conversion in pixels. Control with the original typed RTV and an incompatible family. [API mapping](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/checking-hardware-feature-support) · [Back-buffer casting DDI](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/fully-typed-back-buffers-casting) |
| Video decoder, processor in and processor out | 2 / 2 / 2, 8 / 8 / 8 and 6 / 6 / 9 | `DECODER_OUTPUT`, `VIDEO_PROCESSOR_INPUT` and `VIDEO_PROCESSOR_OUTPUT` are separate announcements. Use the video probes below. |
| Sharing | 65 / 65 / 65 | support2 `SHAREABLE` where available. Open the appropriate handle in a second device/process and verify synchronized changes. The current `osvgpu_open_resource` path restricts descriptors and allocation count. Test the applicable legacy and NT handle models separately. |
| Mono filtering, logic op, tiled | 0 / 0 / 0 each | These rows contain no unconditional requirements. D3D11 mono filtering is unscored because `D3D11_FORMAT_SUPPORT_SHADER_SAMPLE_MONO_TEXT` is reserved. Probe support2 `OUTPUT_MERGER_LOGIC_OP` and `TILED` as applicable. See the optional probes below. |

**Raw and structured buffer probes.** On 10.x query
`D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS` and record
`ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x` alongside its HRESULT.
This is a device option. For raw, create a buffer with `BUFFER_ALLOW_RAW_VIEWS` and both
SRV/UAV binds, a `BUFFEREX` SRV with `D3D11_BUFFEREX_SRV_FLAG_RAW`, and a buffer UAV with
`D3D11_BUFFER_UAV_FLAG_RAW`, both views in `R32_TYPELESS`. For structured, use
`BUFFER_STRUCTURED`, a nonzero `StructureByteStride` matching the shader record, and
`UNKNOWN` buffer views. For each, run a UAV write and a separate SRV read after unbinding
the UAV. Compare the selected byte offset or structure field and preserve a neighboring
element as a control. Record creation, dispatch and readback separately. #371 carries the
10.x raw/structured execution scope. [Buffer view rules](https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-resources-intro)

**Video probes.** With an available video device, use
`ID3D11VideoDevice::CheckVideoDecoderFormat` for the chosen decoder profile GUID and format.
Use `ID3D11VideoProcessorEnumerator::CheckVideoProcessorFormat` for the chosen content
descriptor and record its input and output flags independently. For decode, create the
matching decoder and output view and compare a known decoded frame. For processing, hold a
known-good format fixed at one end and vary the candidate input or output at the other.
Create both processor views, call `VideoProcessorBlt`, and compare the resulting pixels.
Record unavailable video interfaces and failed queries separately from successful queries
with a clear flag. [Video DDI queries](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/ns-d3d10umddi-d3d11_1ddi_videodevicefuncs)

**Optional probes.** The [D3D11 mono-text flag](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_format_support) is reserved and cannot be scored as D3D11 support.
If a separate legacy D3D10 path is exposed, exercise it with an `R1_UNORM` texture,
`D3D10_FILTER_TEXT_1BIT`, a known bit pattern and a separate reference. Report that
result under D3D10. For logic ops, create a blend state with
`ID3D11Device1::CreateBlendState1`, enable a logic op such as XOR with blending disabled,
and compare known source and destination bits against a logic-op-disabled draw. For tiled
resources, record `D3D11_FEATURE_DATA_D3D11_OPTIONS1::TiledResourcesTier` from
`CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1)`. Use
`ID3D11Device2::GetResourceTiling` to select a tile, map it with
`ID3D11DeviceContext2::UpdateTileMappings`, write a known pattern and verify readback.
[Legacy mono filter](https://learn.microsoft.com/en-us/windows/win32/api/d3d10/ne-d3d10-d3d10_filter)

The ten typed buffer view gaps in the earlier section are implementation work outside this
investigation. Keep them separate from the UAV results.

### Multisample requirements across feature levels

The pinned format pages mark the following numbers of cells required. Conditional cells are
excluded from these totals.

| Format requirement | 10_0 | 10_1 | 11_0 |
| --- | ---: | ---: | ---: |
| 4x multisample render target | 0 | 38 | 50 |
| 8x multisample render target | 0 | 1 | 47 |
| Other multisample render-target count | 0 | 1 | 1 |
| Multisample load | 2 | 51 | 53 |
| Multisample resolve | 30 | 30 | 30 |

At all three levels, the 4x and 8x cells for the three R32G32B32 formats (IDs 6–8) are
conditional. The sole required 8x cell at 10_1 and the sole required other-count cell at
both 10_1 and 11_0 are B5G6R5_UNORM (85). The other-count row is distinct from 4x and 8x
and the cell supplies no exact count. The two required load cells at 10_0 are
B8G8R8A8_UNORM_SRGB (91) and B8G8R8X8_UNORM_SRGB (93).

The #386 format flags can be matched to the multisample render-target, load and resolve
bits after a successful query. Qualifying a specific sample count also needs its own
quality-level query and resource creation. Load and resolve need separate functional
readbacks. The retained 1x alpha-to-coverage comparison on #391 belongs to its own
qualified path. The FL11_0 and ps_5_0 native gates below still apply.

### Remaining level rows and limits

- **Texture repeat 16384.** The driver can encode wrap address modes, but sampler creation has no
  maximum-repeat query. A native pixel test needs finite UVs separated by 16384 repeats and
  fractional offsets that survive float precision, a small nonuniform texture, wrap and clamp
  controls, and WARP output. The implementation ceiling remains unmeasured.
- **Primitive count and vertex index 2^32 − 1.** The host draw suite accepts an unsigned max
  starting vertex for a one-vertex stride-zero packet and rejects the same start with count two
  for overflow. Indexed packets also have independent buffer span, alignment and fetched index
  checks. The D3D11 draw arguments and packet counts are 32-bit, and a count is in vertices or
  indices, so a triangle-list draw cannot submit 2^32 − 1 triangles in one call. Neither a
  successful boundary packet nor that API limit measures a maximum primitive count across
  workloads. Do not schedule an unbounded draw to test it.
- **Target-independent rasterization.** Microsoft's Windows 8 UMD requirements distinguish
  limited sample-count-one TIR on 10/10.1/11 from full TIR at 11.1. The two overview
  tables use different API contexts. Check the runtime options HRESULT and
  `MultisampleRTVWithForcedSampleCountOne`, then exercise a rasterizer state with forced
  count one and an eligible render target. Test UAV-only forced sample count independently.
  Existing 4x qualification does not prove either TIR path. [Windows 8 UMD requirements](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/software-requirements) · [Level tables](https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-devices-downlevel-intro)
- **Resource limits.** FL11 lists 16,384-wide 1D/2D and cube resources, 2,048-deep 3D resources,
  and 2,048 slices on 1D/2D arrays. The implementation's limited format/layout support in
  the earlier rows already prevents general compliance. Its tiled array path has a
  32-subresource ceiling. A per-resource byte limit depends on dedicated VRAM, separately
  from per-axis limits. Other examples are 4,096 constant buffer elements, 128 input resource
  slots and 16 sampler slots. The advertised limits and handle/state paths need independent
  coverage at their documented boundaries. [Resource limits](https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-resources-limits)
- **Compute.** FL11 needs cs_5_0, up to 1,024 total threads per group with x/y limits 1,024 and
  z 64, up to 65,535 groups on each axis, and eight UAV slots. 10.x compute is optional and
  has a smaller model, including a one-UAV limit and no atomics. Default UMD compute
  qualification is absent. Small boundary dispatches can test group shapes and UAV
  visibility when the feature exists. No current default execution limit is established.
  [Compute stages](https://learn.microsoft.com/en-us/windows/win32/direct3d11/direct3d-11-advanced-stages-compute-shader)

### Native carryover and release record

For the unmeasured #351 pixels start with asymmetric alpha blending, deliberately unequal MRT
write masks, overlapping element offsets with distinct source values, and an instancing shader
that writes the fetched value to pixels. Compare step 0 with step 1 and step 3 from a nonzero
base instance. For NPOT compare point/linear and clamp/wrap at 65x63 and 33x17, then initialized
and immutable creation, nonzero mip, and supported 1D/3D/cube sides. Record unsupported resource
shapes separately from bad pixels.

For alpha-to-coverage, use #351's qualified path in a separately approved UMD/KMD build with
`OSVGPU_INTERNAL_ALPHA_COVERAGE_1X=1` and verify the miniport capability bit `0x08000000`.
Render solid triangles to one single-sample RGBA8 target, with ordinary blending disabled and
a contrasting clear color. Test alpha 0, 0.5 and 1 with `AlphaToCoverageEnable` off and on.
Read back interior pixels and record coverage counts and patterns per alpha. Repeat the off
draw immediately after the on draw to catch leaked draw state. The off control should paint
all interior pixels at each alpha. A WARP 1x run provides API reference context for this
private driver path. If a separately approved default-off package is used, check that its
off draw paints and record the enabled draw's disposition separately. This isolates 1x
coverage from blending, a dropped draw, and the separate 4x qualification.

For the #188 Texture2DMS cases run `--empty-rest --warp` and `--empty-rest` and retain the exact
`Texture2DMS load, ps_5_0` and `Texture2DMS size, ps_5_0` rows. The executable's exit zero
means it finished collecting. Read the rows and check actual FL11 device creation, compiler and
shader creation, untouched sentinel versus readback and the device-removal status. Both empty
cases need the matched WARP result. The 4.0/4.1 controls supply evidence at their own profiles.
The vGPU portion is gated on #282's qualified 11_0 device. A released 10.x driver can supply
10.x query data before then.

#378 keeps the raw Vulkan compiler argument record alongside the package and the release wrapper
compares both records before and after pack. `BUILD-FLAGS` still describes a switch inventory.
It cannot recover previous environment contents or reconstruct historical trial binaries.
Compiler identity, SDK/WDK, Mesa inputs and external tools still need their own pins for
reproducibility. The optional policy for rejecting unknown inputs is deferred. This pass changes
neither packaging behavior nor feature-level exposure.

### Follow-up on repeat, draw bounds, and limited TIR

This offline pass uses source `eb7b4387`. The draw fixture compiles the production validator and
encoder, then decodes the emitted methods on the CPU. The synthetic buffer records describe
bounds only. The fixture allocates no corresponding GPU memory and submits no commands.

- **Primitive count and vertex index.** A stride-zero draw with count 4,294,967,295 and first
  vertex 0 or 1 validates and keeps the two full-width fields in method 0x0270. First vertex 2
  with that count fails the inclusive end check. First vertex 4,294,967,295 with count 1 also
  validates and encodes at stride zero. With stride 32 and the same small vertex buffer it
  fails the input-fetch byte bound. This verifies the representation of first and count and
  the software bounds. A count of vertices cannot establish a count of primitives.
- **Indexed bounds.** With synthetic index-buffer width 4,294,967,292 bytes, offset and first
  both zero, the validator accepts 1,073,741,823 R32_UINT elements or 2,147,483,646 R16_UINT
  elements and rejects one additional element in either format. The index span is checked
  before the base draw is validated. The validator does not read GPU index contents. The
  range of values stored in the buffer and actual GPU fetch behavior remain unmeasured.
- **Texture repeat.** The sampler encoder emits selector zero on each wrap axis. Changing U
  to clamp changes the low word from 0x00002000 to 0x00002002, and address mode zero is
  rejected. The sampler stores addressing modes and no coordinate/repeat limit. This
  isolates the encoder coverage from the still-unmeasured repeat ceiling. For a future
  pixel check, use point sampling of a nonuniform texture at 0.25, 16,384.25 and −16,383.75
  with an interior-pixel readback. The latter two have the same fractional part and the
  clamp control should distinguish the out-of-range coordinates.
- **Limited TIR.** The WDK's `D3D11_1_DDI_RASTERIZER_DESC` adds `ForcedSampleCount`. The
  current UMD tables bind `osvgpu_create_rasterizer_state` to a
  `D3D10_DDI_RASTERIZER_DESC` state object, which has no field for it. The optional 11.0
  table uses the same callback. The current D3D state path therefore has no explicit
  propagation of a forced sample count into the draw. This is a source gap specific to
  limited TIR. The existing rasterizer's `MultisampleEnable` or the Vulkan sample-count
  path supplies no evidence for that D3D11.1 DDI operation. A future Windows check should
  record both the options query and `CreateRasterizerState1` result, then compare coverage
  on an eligible multisampled target with depth/stencil disabled, force count 1 versus
  force count 0. An ordinary 1x target alone cannot distinguish the forced path from the
  baseline. [Windows 8 limited TIR](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/directx-feature-improvements-in-windows-8) · [DDI rasterizer descriptor](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/ns-d3d10umddi-d3d11_1_ddi_rasterizer_desc)

The runtime format collection and pixel checks remain with #386. Native 11_0 queries and
the two `ps_5_0` Texture2DMS rows still need the qualified #282 device. The typed buffer
view implementation gaps remain separate work. The release-side policy for unknown flags
remains optional and is outside this measurement.
