/* Real SM5 frontend and production callback table. Kernel callbacks capture
 * packages and provide CPU mappings without opening a graphics adapter. */
#define COBJMACROS
#include <d3dcompiler.h>
#include "osvgpu/wddm_compute_general.h"

static osvgpu_umd_device *compute_device;
static unsigned compute_submits, compute_allocations, compute_releases;
static void *compute_mappings[16];
static struct osvgpu_wddm_compute_general compute_packet;
static D3DDDI_ALLOCATIONLIST compute_refs[9];

static HRESULT APIENTRY compute_allocate(HANDLE h, D3DDDICB_ALLOCATE *args)
{
    (void)h;
    check(args->NumAllocations == 1 && compute_allocations + 1 < ARRAYSIZE(compute_mappings),
        "one mock backing allocation");
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    check(desc->magic == OSVGPU_UMD_RESOURCE_MAGIC && info->pSystemMem, "real backing");
    info->hAllocation = ++compute_allocations;
    compute_mappings[info->hAllocation] = (void *)info->pSystemMem;
    return S_OK;
}

static HRESULT APIENTRY compute_deallocate(HANDLE h, const D3DDDICB_DEALLOCATE *args)
{
    (void)h;
    check(args->hResource || (args->NumAllocations == 1 && *args->HandleList),
        "deallocate by resource or allocation");
    ++compute_releases;
    return S_OK;
}

static HRESULT APIENTRY compute_resident(HANDLE h, D3DDDI_MAKERESIDENT *args)
{
    (void)h;
    (void)args;
    return S_OK;
}

static HRESULT APIENTRY compute_lock(HANDLE h, D3DDDICB_LOCK *args)
{
    (void)h;
    check(args->hAllocation && args->hAllocation <= compute_allocations, "lock owned allocation");
    args->pData = compute_mappings[args->hAllocation];
    return S_OK;
}

static HRESULT APIENTRY compute_unlock(HANDLE h, const D3DDDICB_UNLOCK *args)
{
    (void)h;
    check(args->NumAllocations != 0, "unlock mapped allocation");
    return S_OK;
}

static HRESULT APIENTRY compute_escape(HANDLE h, const D3DDDICB_ESCAPE *args)
{
    check(h == (HANDLE)1 && args->hDevice == (HANDLE)2 && !args->hContext && !contexts,
        "compute bind uses the runtime handles before creating context");
    const osvgpu_escape_packet *packet = args->pPrivateDriverData;
    check(args->PrivateDriverDataSize == sizeof(*packet) &&
        packet->operation == OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS, "compute bind escape");
    return S_OK;
}

static HRESULT APIENTRY compute_render(HANDLE h, D3DDDICB_RENDER *args)
{
    (void)h;
    check(args->CommandLength == OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES &&
        args->NumAllocations <= ARRAYSIZE(compute_refs) && !args->NumPatchLocations,
        "direct render ABI");
    memcpy(&compute_packet, compute_device->command_buffer, args->CommandLength);
    memcpy(compute_refs, compute_device->allocation_list, args->NumAllocations * sizeof(compute_refs[0]));
    check(osvgpu_validate_wddm_compute_general(&compute_packet, args->CommandLength) == OSVGPU_OK &&
        args->NumAllocations == compute_packet.bindings + 1, "compute packet validates");
    check(compute_refs[0].hAllocation && !compute_refs[0].WriteOperation, "program read allocation");
    struct osvgpu_wddm_compute_range allocations[8] = {0};
    for (UINT i = 0; i < compute_packet.bindings; ++i)
        allocations[i] = (struct osvgpu_wddm_compute_range){0x1000000u + i * 0x100000u, 4096};
    const struct osvgpu_wddm_compute_range code = {0x4000000, 4096};
    const struct osvgpu_wddm_compute_range control = {0x5000000, 4096};
    struct osvgpu_wddm_compute_launch launch;
    check(osvgpu_build_wddm_compute_general(&compute_packet, allocations, compute_packet.bindings,
        code, control, 1, &launch) == OSVGPU_OK, "shared C997 compute launch encoder");
    ++compute_submits;
    return S_OK;
}

static const UINT *typed_compute_tokens(ID3DBlob *blob)
{
    const UINT *words = ID3D10Blob_GetBufferPointer(blob);
    const size_t bytes = ID3D10Blob_GetBufferSize(blob);
    check(bytes >= 32 && words[0] == 0x43425844u && words[7] <= (bytes - 32) / 4,
        "compiled DXBC header");
    for (UINT i = 0; i < words[7]; ++i) {
        const UINT offset = words[8 + i];
        if ((offset & 3u) || offset > bytes - 16) continue;
        const UINT *chunk = words + offset / 4;
        if (chunk[0] == 0x58454853u &&
            chunk[1] <= bytes - offset - 8 && chunk[3] <= chunk[1] / 4)
            return chunk + 2;
    }
    check(FALSE, "SM5 instruction chunk");
    return NULL;
}

static D3D10DDI_HSHADER create_compute_shader(const D3D11DDI_DEVICEFUNCS *table,
    D3D10DDI_HDEVICE handle, const char *source)
{
    osvgpu_umd_device *device = handle.pDrvPrivate;
    ID3DBlob *blob = NULL, *messages = NULL;
    const HRESULT compiled = D3DCompile(source, strlen(source), NULL, NULL, NULL,
        "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &messages);
    if (messages) {
        fputs(ID3D10Blob_GetBufferPointer(messages), stderr);
        ID3D10Blob_Release(messages);
    }
    check(SUCCEEDED(compiled) && blob, "compile representative SM5 HLSL");
    const UINT *tokens = typed_compute_tokens(blob);
    const SIZE_T private_size = table->pfnCalcPrivateShaderSize(handle, tokens, NULL);
    check(private_size == sizeof(osvgpu_umd_compute_program), "compute shader private size");
    D3D10DDI_HSHADER shader = {calloc(1, private_size)};
    check(shader.pDrvPrivate != NULL, "allocate compute shader state");
    table->pfnCreateComputeShader(handle, tokens, shader, (D3D10DDI_HRTSHADER){0});
    if (errors && device->compile_compute) {
        struct osvgpu_spirv_compute_profile diagnostic = {
            .size = sizeof(diagnostic), .abi = OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI,
            .native.program = {.size = sizeof(diagnostic.native.program), .abi = OSVGPU_COMPILER_ABI},
        };
        char message[256];
        int rc = device->compile_compute(tokens, tokens[1], &diagnostic, message, sizeof(message));
        fprintf(stderr, "compute frontend %d %s\n", rc, message);
        for (UINT i = 0; i < tokens[1]; ++i) fprintf(stderr, "%08x ", tokens[i]);
        fputc('\n', stderr);
        if (!rc) device->free_native(&diagnostic.native.program);
    }
    check(!errors && device->compute_programs == shader.pDrvPrivate, "real compute shader created");
    ID3D10Blob_Release(blob);
    return shader;
}

static void test_production_compute(const D3D10DDI_ADAPTERFUNCS *adapter, D3D10DDI_HADAPTER adapter_handle)
{
    static osvgpu_umd_device device;
    D3D11DDI_DEVICEFUNCS table;
    D3DDDI_DEVICECALLBACKS runtime = callbacks;
    runtime.pfnAllocateCb = compute_allocate;
    runtime.pfnDeallocateCb = compute_deallocate;
    runtime.pfnRenderCb = compute_render;
    runtime.pfnLockCb = compute_lock;
    runtime.pfnUnlockCb = compute_unlock;
    runtime.pfnEscapeCb = compute_escape;
    runtime.pfnMakeResidentCb = compute_resident;
    D3D10DDI_HDEVICE handle = {&device};
    D3D10DDIARG_CREATEDEVICE args = {
        .Interface = D3D11_0_7_DDI_INTERFACE_VERSION,
        .Flags = D3D11DDI_3DPIPELINELEVEL_11_0 << D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT,
        .hRTDevice = {(HANDLE)2}, .hDrvDevice = handle, .pKTCallbacks = &runtime,
        .pDeviceFuncs = (D3D10DDI_DEVICEFUNCS *)&table, .pUMCallbacks = &core_callbacks,
    };
    osvgpu_umd_adapter *state = osvgpu_adapter_from_handle(adapter_handle);
    state->features4 |= OSVGPU_UMD_FEATURE4_D3D11_COMPUTE;
    state->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE;
    check(adapter->pfnCreateDevice(adapter_handle, &args) == S_OK && device.compute_bound,
        "create negotiated compute device");
    compute_device = &device;

    const char source[] = "RWBuffer<uint> dst : register(u2);"
        "RWTexture2D<uint> img : register(u5);"
        "[numthreads(2,1,1)] void main(uint3 id : SV_DispatchThreadID) {"
        "dst[id.x] = img[id.xy] + id.x * 2 + 5; img[id.xy] = dst[id.x]; }";
    D3D10DDI_HSHADER shader = create_compute_shader(&table, handle, source);

    static const char *const gl_programs[] = {
        "[numthreads(2,3,1)] void main() {}",
        "RWBuffer<uint> input : register(u0); RWBuffer<uint> output : register(u1);"
        "[numthreads(2,1,1)] void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID) {"
        "output[id.x] = input[id.x] * 3u + group.x; }",
        "RWTexture2D<uint> img : register(u0); [numthreads(2,2,1)] "
        "void main(uint3 id : SV_DispatchThreadID) { img[id.xy] = 7u + id.x + 10u * id.y; }",
        "RWTexture2D<uint> img : register(u0); RWBuffer<uint> data : register(u1); "
        "[numthreads(2,2,1)] void main(uint3 id : SV_DispatchThreadID) { "
        "data[id.x + id.y * 2u] = img[id.xy]; }",
    };
    for (UINT i = 0; i < ARRAYSIZE(gl_programs); ++i) {
        const D3D10DDI_HSHADER gl_shader = create_compute_shader(&table, handle, gl_programs[i]);
        QUIET(table.pfnDestroyShader(handle, gl_shader));
        free(gl_shader.pDrvPrivate);
    }
    puts("D3D11 compute: empty, SSBO, write-only image and image-to-SSBO shader creation passed");

    UINT buffer_data[16] = {0}, image_data[4] = {11, 12, 13, 14};
    UINT indirect_data[4] = {0, 2, 1, 1};
    D3D10_DDIARG_SUBRESOURCE_UP init[] = {
        {.pSysMem = buffer_data}, {.pSysMem = image_data, .SysMemPitch = 16},
        {.pSysMem = indirect_data},
    };
    D3D10DDI_MIPINFO mips[] = {
        {64, 1, 1, 64, 1, 1}, {4, 1, 1, 4, 1, 1}, {16, 1, 1, 16, 1, 1},
    };
    osvgpu_umd_resource resources[3] = {0};
    for (UINT i = 0; i < 3; ++i) {
        const BOOL image = i == 1;
        const D3D11DDIARG_CREATERESOURCE resource = {
            .pMipInfoList = &mips[i], .pInitialDataUP = &init[i],
            .ResourceDimension = image ? D3D10DDIRESOURCE_TEXTURE2D : D3D10DDIRESOURCE_BUFFER,
            .Usage = D3D10_DDI_USAGE_DEFAULT,
            .BindFlags = i < 2 ? D3D11_DDI_BIND_UNORDERED_ACCESS : 0,
            .MiscFlags = i == 2 ? D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS : 0,
            .Format = image ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_UNKNOWN,
            .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1,
        };
        check(table.pfnCalcPrivateResourceSize(handle, &resource) == sizeof(resources[0]), "resource size");
        QUIET(table.pfnCreateResource(handle, &resource, (D3D10DDI_HRESOURCE){&resources[i]},
            (D3D10DDI_HRTRESOURCE){&resources[i]}));
    }
    osvgpu_umd_uav uavs[2] = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW views[] = {{&uavs[0]}, {&uavs[1]}};
    for (UINT i = 0; i < 2; ++i) {
        D3D11DDIARG_CREATEUNORDEREDACCESSVIEW view = {
            .hDrvResource = {&resources[i]}, .Format = DXGI_FORMAT_R32_UINT,
            .ResourceDimension = i ? D3D10DDIRESOURCE_TEXTURE2D : D3D10DDIRESOURCE_BUFFER,
        };
        if (i) view.Tex2D.ArraySize = 1;
        else {
            view.Buffer.FirstElement = 4;
            view.Buffer.NumElements = 8;
        }
        check(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &view) == sizeof(uavs[0]),
            "UAV size");
        QUIET(table.pfnCreateUnorderedAccessView(handle, &view, views[i],
            (D3D11DDI_HRTUNORDEREDACCESSVIEW){0}));
    }
    QUIET(table.pfnCsSetShader(handle, shader));
    QUIET(table.pfnCsSetUnorderedAccessViews(handle, 2, 1, views, NULL));
    QUIET(table.pfnCsSetUnorderedAccessViews(handle, 5, 1, views + 1, NULL));
    QUIET(table.pfnDispatch(handle, 0, 1, 1));
    check(!compute_submits, "zero-grid dispatch is quiet");
    QUIET(table.pfnDispatch(handle, 2, 1, 1));
    check(compute_submits == 1 && compute_packet.grid[0] == 2 && compute_packet.local[0] == 2 &&
        compute_packet.bindings == 2, "direct grid and shader local size");
    for (UINT i = 0; i < 2; ++i) {
        const struct osvgpu_wddm_compute_binding *binding = &compute_packet.buffer[i];
        const BOOL buffer = (binding->access & OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER) != 0;
        const UINT index = buffer ? 0 : 1;
        check(compute_refs[i + 1].hAllocation == resources[index].allocation &&
            compute_refs[i + 1].WriteOperation && resources[index].gpu_referenced &&
            binding->offset == (buffer ? 16u : 0u) &&
            binding->bytes == (buffer ? 32u : resources[index].desc.allocation_bytes),
            "typed allocation, range and write ordering");
    }
    QUIET(table.pfnDispatchIndirect(handle, (D3D10DDI_HRESOURCE){&resources[2]}, 4));
    check(compute_submits == 2 && compute_packet.grid[0] == 2, "indirect reads a nonzero offset");
    table.pfnDispatchIndirect(handle, (D3D10DDI_HRESOURCE){&resources[2]}, 6);
    check(errors == 1 && last_status == E_INVALIDARG && compute_submits == 2,
        "unaligned indirect argument refused");
    errors = 0;
    const UINT clear[4] = {0x11223344u, 2, 3, 4};
    QUIET(table.pfnClearUnorderedAccessViewUint(handle, views[0], clear));
    UINT *buffer_map = compute_mappings[resources[0].allocation];
    for (UINT i = 0; i < ARRAYSIZE(buffer_data); ++i)
        check(buffer_map[i] == (i >= 4 && i < 12 ? clear[0] : 0), "buffer clear range guards");
    QUIET(table.pfnClearUnorderedAccessViewUint(handle, views[1], clear));

    const D3D11DDIARG_CREATERESOURCE stage_desc = {
        .pMipInfoList = &mips[1], .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_STAGING, .MapFlags = D3D10_DDI_CPU_ACCESS_READ,
        .Format = DXGI_FORMAT_R32_UINT, .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1,
    };
    osvgpu_umd_resource staged = {0};
    D3D10DDI_HRESOURCE stage = {&staged};
    QUIET(table.pfnCreateResource(handle, &stage_desc, stage, (D3D10DDI_HRTRESOURCE){&staged}));
    QUIET(table.pfnResourceCopy(handle, stage, (D3D10DDI_HRESOURCE){&resources[1]}));
    D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
    QUIET(table.pfnStagingResourceMap(handle, stage, 0, D3D10_DDI_MAP_READ, 0, &mapped));
    check(mapped.pData && mapped.RowPitch >= sizeof(image_data), "staging row pitch");
    for (UINT i = 0; i < ARRAYSIZE(image_data); ++i)
        check(((UINT *)mapped.pData)[i] == clear[0], "R32_UINT readback from tiled backing");
    QUIET(table.pfnStagingResourceUnmap(handle, stage, 0));
    QUIET(table.pfnDestroyResource(handle, stage));
    puts("D3D11 compute: integer UAV clear range and Texture2D staging readback passed");

    QUIET(table.pfnDestroyUnorderedAccessView(handle, views[0]));
    check(!device.compute_uavs[2], "destroy clears bound UAV");
    table.pfnDispatch(handle, 2, 1, 1);
    check(errors == 1 && last_status == E_INVALIDARG && compute_submits == 2,
        "dispatch with missing UAV refused");
    errors = 0;
    QUIET(table.pfnDestroyUnorderedAccessView(handle, views[1]));
    QUIET(table.pfnDestroyShader(handle, shader));
    check(!device.compute_programs && !device.cs_program, "destroy clears bound compute program");
    free(shader.pDrvPrivate);
    for (UINT i = 0; i < 3; ++i)
        QUIET(table.pfnDestroyResource(handle, (D3D10DDI_HRESOURCE){&resources[i]}));
    table.pfnDestroyDevice(handle);
    check(compute_allocations == 9 && compute_releases == 9 && !contexts && !queues,
        "every production allocation and runtime object released");
    puts("D3D11 compute: real SM5 compilation, buffer/image UAVs, direct/indirect packets and destruction passed");
}
