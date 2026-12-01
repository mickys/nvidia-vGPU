# D3D11 feature level 10: what raw and structured buffers and `cs_4_0` still need (card #253, first piece, 2026-12-01)

Follow-up to the decision in `d3d11-fl11-compute-not-offered-20261130.md`; the rest of the work is card #277. This is
the inventory the card asks for first. **Nothing is implemented here and the driver is unchanged.** Source read at
`16409243`; line numbers are not given, names are.

## The short answer

The cap cannot be published by the driver as it is offered today. By Microsoft's page for `D3D11DDI_SHADER_CAPS`, with
`D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X` (`0x2`) set

> The runtime can successfully call the driver's CreateComputeShader function to create a compute shader and the
> driver's CreateShaderResourceView(D3D11) and CreateUnorderedAccessView functions to create raw and structured
> buffers.

Those are entries of the Direct3D 11 device tables. In the WDK header (`d3d10umddi.h`, 10.0.26100)
`pfnCreateComputeShader` is a member of `D3D11DDI_DEVICEFUNCS` and later tables, and `D3D10_1DDI_DEVICEFUNCS` has no
compute, dispatch or unordered-access member. **The driver offers the Direct3D 10.0 and 10.1 DDI versions only**
(`osvgpu_get_supported_versions`; `osvgpu_supports_device_interface` accepts nothing else). So the first thing missing
is a Direct3D 11 DDI at pipeline level 10_x. That the runtime ignores the bit from a 10.x-only driver was not tried;
it is concluded from there being no entry point it could call. Card #254 (a feature level 11_0 device) needs the same
DDI admission.

## What refuses the shaders today

#189's run saw `ps_4_0` raw and structured pixel shaders and `cs_4_0` shaders fail with `E_INVALIDARG` and left open
whether the compiler or the driver refuses them. **On the evidence here it is neither, but the runtime** (concluded,
not traced: no DDI trace of that run exists):

- a create-shader DDI returns nothing; Microsoft's pages for `PFND3D10DDI_CREATEPIXELSHADER` (the 10.x entry the
  `ps_4_0` cases would go through) and `PFND3D11DDI_CREATECOMPUTESHADER` allow the driver to report only
  `E_OUTOFMEMORY` or `D3DDDIERR_DEVICEREMOVED`, and this driver's shared create path reports only those two. It cannot
  produce the `E_INVALIDARG` the program saw. A refused size query would not either: the driver's refused sizes have
  reached applications as out of memory (seen for resources, #170);
- the compiler accepts the two pixel shader kinds (below).

## The compiler, measured

A throwaway program compiled HLSL with Microsoft's `d3dcompiler_47.dll` and passed the token stream to the compiler
DLL built from `16409243`, with the flags the D3D10/11 driver sets for every shader (the card's evidence has the
program and its output). It ran under Wine. Nothing ran on a GPU.

| Shader | `osvgpu_shader_validate` | Compiler |
| --- | --- | --- |
| `ps_4_0` `Texture2D.Load` (control) | accepts | compiles, slot 0 in `srv_mask` |
| `ps_4_0` `Buffer<float4>.Load` (control) | accepts | compiles, slot 0 also in `buffer_mask` |
| `ps_4_0` `ByteAddressBuffer.Load4` | accepts | **compiles**, slot 0 also in `buffer_mask` |
| `ps_4_0` `StructuredBuffer` of a two-member struct | accepts | **compiles**, slot 0 also in `buffer_mask` |
| `cs_4_0` `RWByteAddressBuffer.Store` | **refuses** (program type 5) | **refuses**: "Invalid compiler request or output ownership" |
| `cs_4_0` structured in, `RWStructuredBuffer` out | **refuses** | **refuses**, the same |

So raw and structured pixel loads are admitted and marked like typed buffer loads. **What the compiled loads expect the
bound descriptor to be, and whether they would read the right bytes, was not established.** Every compute shader stops
at `osvgpu_shader_validate` (`src/shader.c`: program types above geometry are refused), which both the user-mode driver
and the compiler call first; the miniport does not link it. Behind that check `osvgpu_compile` has no path for a
Shader Model 4 compute shader: it declares bindings for vertex, pixel and geometry shaders only. The compiler's compute
code serves its SPIR-V entry points.

## The pieces, in tree and missing

| Piece | In tree | Missing |
| --- | --- | --- |
| DDI version | `osvgpu_init_11_table` builds a `D3D11DDI_DEVICEFUNCS`; only tests call it (its comment: kept apart from the 10.x admission gate until the 11.0 callbacks are qualified). Which of its slots are empty or unfit was **not** audited | offering and accepting a Direct3D 11 interface at pipeline level 10_x |
| Caps | `D3D11DDICAPS_SHADER` is answered | the answer is `Caps = 0` |
| Buffer creation (D3D11 DDI) | `osvgpu_translate_resource_11` | it refuses any `ByteStride` (structured buffers) and the misc flags `D3D11_DDI_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS` and `..._BUFFER_STRUCTURED` |
| Shader resource views | typed buffer views | `osvgpu_translate_srv_11` refuses `D3D11DDIRESOURCE_BUFFEREX`; there is no raw or structured view anywhere in `src/um` |
| Unordered access views | create, destroy and the two clears, for typed views of default-usage buffers | any `Buffer.Flags` (raw, append, counter) is refused; textures are refused |
| Pixel-stage raw and structured loads | the compiler compiles them (above) | the views to bind, and a check that the loads read through them correctly |
| `cs_4_0` creation | none: no `pfnCreateComputeShader` is implemented in `src/um` | validation of the program type, a DXBC compute path in the compiler, and the DDI create |
| Compute binding and dispatch | private callbacks in `osvgpu_umd_compute.inc`, installed only when `qualify_compute_prepare` is set (only `tests/test_umd_draw.c` sets it): one `R32_UINT` view, a program made from SPIR-V metadata that only the test builds, `Dispatch(1,1,1)` only | compute-stage shader resources, constant buffers and samplers, several views, real group counts, and programs from `cs_4_0` |
| Miniport | the `COMPUTE_PREPARE` packet runs only with `OSVGPU_INTERNAL_SPIRV_COMPUTE=1` (default 0; without it the miniport sets up a compute channel and, if that works, answers `STATUS_NOT_SUPPORTED`); a second, general compute path, the one the Vulkan driver's packets use, needs that switch and `OSVGPU_INTERNAL_PROCESS_COMPUTE=1` (default 0) | a path a default-build D3D `Dispatch` can use; which of the two to build it on was not examined |

## An order to take them in

1. **The Direct3D 11 DDI at pipeline level 10_x**, with #254: offer and accept it, audit every slot of the 11 table,
   keep the cap 0. It changes the default build's D3D path for every program, so it needs a guest regression of its
   own before anything is added on top.
2. **Raw and structured buffers in the pixel and vertex stages:** creation, the two view kinds, and a draw that proves
   the loads (offline against the descriptor, then a guest readback against WARP).
3. **`cs_4_0` creation:** the validator (it is shared by the driver and the compiler), the compiler's DXBC compute
   path, and the DDI create.
4. **Binding and `Dispatch`**, in the driver and the miniport.
5. **The cap**, only when 2 to 4 work, proven by `test_d3d11_default_sampler --empty-rest`'s raw, structured and
   `cs_4_0` cases on a guest.

The order is a proposal: nothing here shows that 2 can be reached from an application before 5. With the cap at 0,
#189's run could not create these shaders; that the runtime refused them, and for the cap, is concluded above, not
traced. **Whether the runtime also refuses raw or structured buffers and views while the cap is 0 has not been
observed:** that run created none on our adapter, because each case makes its shader first and makes a buffer or view
only if that works, and nothing read here says what an application can create then. If the shaders are refused for the
cap, as concluded, a guest proof of piece 2 needs a build that sets the cap for its own test.

## Not covered

No guest or GPU run, and no DDI trace. The 11 table's slots were not audited. `ps_4_1`, vertex and geometry shaders
with raw or structured loads, `GetDimensions`, and compute with group-shared memory or atomics were not compiled.
`UpdateSubresource`, copies and `Map` of structured buffers were not looked at.
