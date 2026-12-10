/* D3D12 capability answers, device creation and the DDI tables, compiled with
 * OSVGPU_INTERNAL_D3D12.
 *
 * A feature level 11_0 device can be created and released, and it has command
 * queues, pools, recorders and lists (osvgpu_umd_d3d12_queue.inc). While it
 * creates a device the runtime builds a root signature, shaders, fixed state and
 * pipeline states of its own, makes them resident and creates a command pool:
 * those calls, and the notice of a fence, succeed and make nothing. Other create
 * calls refuse and every other function answers E_NOTIMPL (functions without a
 * result do nothing) except for the linear heap and resource DDIs below.
 * Descriptors and GPU clear/copy commands are separate from resource creation. */
#include <stddef.h>

#define OSVGPU_D3D12_VERSION D3D12DDI_SUPPORTED_0062
#define OSVGPU_D3D12_DEVICE_MAGIC 0x44323144u

struct osvgpu_d3d12_device {
    UINT magic;
    HANDLE runtime_device;
    D3D12DDI_HADAPTER adapter;
    const D3DDDI_DEVICECALLBACKS *kernel;
    const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 *core;
    volatile LONG removed; /* reported to the runtime once */
    HANDLE runtime_adapter; /* for pfnEscapeCb */
    /* Whether the miniport gave the process's channel its copy object, asked
     * by the first queue that gets a context (OSVGPU_D3D12_COPY_*, card #264). */
    volatile LONG copy;
};

static struct osvgpu_d3d12_device *osvgpu_d3d12_device_from(D3D12DDI_HDEVICE handle)
{
    struct osvgpu_d3d12_device *device = handle.pDrvPrivate;
    return device && device->magic == OSVGPU_D3D12_DEVICE_MAGIC ? device : NULL;
}

/* Fill identifies an adapter, and the runtime can offer fresh handles
 * during each device creation. Both list tables use the same implementation. */
static void osvgpu_d3d12_update_list_table(D3D12DDI_HADAPTER handle, D3D12DDI_HRTTABLE table)
{
    AcquireSRWLockExclusive(&adapter_lock);
    for (struct adapter12 *adapter = adapters; adapter; adapter = adapter->next) {
        if (adapter->id == (UINT_PTR)handle.pDrvPrivate) {
            adapter->list_table = table;
            break;
        }
    }
    ReleaseSRWLockExclusive(&adapter_lock);
}

static D3D12DDI_HRTTABLE osvgpu_d3d12_list_table(D3D12DDI_HADAPTER handle)
{
    D3D12DDI_HRTTABLE table = {0};
    AcquireSRWLockShared(&adapter_lock);
    for (const struct adapter12 *adapter = adapters; adapter; adapter = adapter->next) {
        if (adapter->id == (UINT_PTR)handle.pDrvPrivate) {
            table = adapter->list_table;
            break;
        }
    }
    ReleaseSRWLockShared(&adapter_lock);
    return table;
}

#include "osvgpu_umd_d3d12_queue.inc"
#include "osvgpu_umd_d3d12_resource.inc"

/* The caps types here are those the runtime asked for during device creation.
 * A member not set below says "not supported". The values that are set are ones
 * D3D12Core.dll 10.0.26100.9818 rejects the device without. */
static HRESULT APIENTRY osvgpu_d3d12_get_caps(D3D12DDI_HADAPTER adapter,
    const D3D12DDIARG_GETCAPS *args)
{
    (void)adapter;
    if (!args || !args->pData)
        return E_INVALIDARG;
    if (args->Type == D3D12DDICAPS_TYPE_0011_SHADER_MODELS) {
        D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *models = args->pData;
        if (args->DataSize < sizeof(*models) || !models->pNumShaderModelsSupported)
            return E_INVALIDARG;
        if (models->pShaderModelsSupported && *models->pNumShaderModelsSupported)
            models->pShaderModelsSupported[0] = D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011;
        *models->pNumShaderModelsSupported = 1;
        return S_OK;
    }
    if (args->Type == D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1) {
        /* An input and an output member: the buffer is not cleared. */
        D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 *support = args->pData;
        if (args->DataSize < sizeof(*support))
            return E_INVALIDARG;
        support->MaximumDriverSupportedFeatureLevel = D3D12DDI_3DPIPELINELEVEL_11_0;
        return S_OK;
    }
    OSVGPU_D3D12_TRACE("D3D12 GetCaps type", args->Type);
    OSVGPU_D3D12_TRACE("D3D12 GetCaps bytes", args->DataSize);
    memset(args->pData, 0, args->DataSize);
    if (args->Type == D3D12DDICAPS_TYPE_3DPIPELINESUPPORT &&
        args->DataSize >= sizeof(D3D12DDI_3DPIPELINELEVEL)) {
        *(D3D12DDI_3DPIPELINELEVEL *)args->pData = D3D12DDI_3DPIPELINELEVEL_11_0;
    } else if (args->Type == D3D12DDICAPS_TYPE_D3D12_OPTIONS &&
        args->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0052)) {
        D3D12DDI_D3D12_OPTIONS_DATA_0052 *options = args->pData;
        options->ResourceBindingTier = D3D12DDI_RESOURCE_BINDING_TIER_1;
        options->ResourceHeapTier = D3D12DDI_RESOURCE_HEAP_TIER_1;
        OSVGPU_D3D12_TRACE("D3D12 GetCaps resource heap tier", options->ResourceHeapTier);
    } else if (args->Type == D3D12DDICAPS_TYPE_SHADER &&
        args->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0042)) {
        /* Lane counts are required although wave operations are not offered. */
        D3D12DDI_SHADER_CAPS_0042 *shader = args->pData;
        shader->WaveLaneCountMin = shader->WaveLaneCountMax = 32;
        shader->TotalLaneCount = 4096;
    } else if (args->Type == D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE &&
        args->DataSize >= sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041)) {
        /* IO coherence is required on amd64: PCIe is coherent. */
        ((D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 *)args->pData)->IOCoherent = TRUE;
        OSVGPU_D3D12_TRACE("D3D12 GetCaps memory architecture UMA=0 IOCoherent=1", S_OK);
    } else if (args->Type == D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS &&
        args->DataSize >= sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS)) {
        /* Pitch-linear resources and copy footprints share these bounds. */
        D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *layout = args->pData;
        for (unsigned i = 0; i < 2; ++i) {
            layout->SubCaps[i].MaxElementSize = 16;
            layout->SubCaps[i].BaseOffsetAlignment = 512;
            layout->SubCaps[i].PitchAlignment = 256;
            layout->SubCaps[i].DepthPitchAlignment = 256;
        }
    } else if (args->Type == D3D12DDICAPS_TYPE_GPUVA_CAPS &&
        args->DataSize >= sizeof(D3D12DDI_GPUVA_CAPS_0004)) {
        ((D3D12DDI_GPUVA_CAPS_0004 *)args->pData)->MaxGPUVirtualAddressBitsPerResource = 40;
        OSVGPU_D3D12_TRACE("D3D12 GetCaps GPUVA bits per resource", 40);
    }
    return S_OK;
}

static SIZE_T APIENTRY osvgpu_d3d12_calc_private_device_size(D3D12DDI_HADAPTER adapter,
    const D3D12DDIARG_CALCPRIVATEDEVICESIZE *args)
{
    (void)adapter;
    (void)args;
    return sizeof(struct osvgpu_d3d12_device);
}

static HRESULT APIENTRY osvgpu_d3d12_create_device(D3D12DDI_HADAPTER adapter,
    const D3D12DDIARG_CREATEDEVICE_0003 *args)
{
    /* A version token is the interface version over the runtime's version, whose
     * low 16 bits are a revision. */
    if (!args || !args->hDrvDevice.pDrvPrivate ||
        args->Interface != (UINT)(OSVGPU_D3D12_VERSION >> 32) ||
        (args->Version & 0xffff0000u) != (UINT)OSVGPU_D3D12_VERSION)
        return E_INVALIDARG;
    OSVGPU_D3D12_TRACE("D3D12 CreateDevice negotiated interface", args->Interface);
    OSVGPU_D3D12_TRACE("D3D12 CreateDevice negotiated version", args->Version);
    /* The callbacks are checked where they are needed, by queue and list
     * creation: the device itself calls none. */
    struct osvgpu_d3d12_device *device = args->hDrvDevice.pDrvPrivate;
    *device = (struct osvgpu_d3d12_device){
        .magic = OSVGPU_D3D12_DEVICE_MAGIC,
        .runtime_device = args->hRTDevice.handle,
        .adapter = adapter,
        .kernel = args->pKTCallbacks,
        .core = args->p12UMCallbacks_0062,
        .runtime_adapter = osvgpu_d3d12_runtime_adapter(adapter),
    };
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_device(D3D12DDI_HDEVICE handle)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    if (device)
        device->magic = 0;
}

static HRESULT APIENTRY osvgpu_d3d12_get_optional_tables(D3D12DDI_HADAPTER adapter,
    UINT32 *entries, D3D12DDI_TABLE_REQUEST *requests)
{
    (void)adapter;
    (void)requests;
    if (!entries)
        return E_INVALIDARG;
    *entries = 0;
    return S_OK;
}

/* Refuses to create an object. A DDI create call may fail only with
 * E_OUTOFMEMORY (or device removed): the runtime removes the device for any
 * other status, so this is what leaves it usable. */
static HRESULT APIENTRY osvgpu_d3d12_cannot_create(void)
{
    return E_OUTOFMEMORY;
}

/* A call the runtime needs while it creates a device; nothing is made. */
static HRESULT APIENTRY osvgpu_d3d12_placeholder(void)
{
    return S_OK;
}

/* Private storage for objects nothing is kept in. */
static SIZE_T APIENTRY osvgpu_d3d12_object_size(void)
{
    return sizeof(void *);
}

static UINT APIENTRY osvgpu_d3d12_descriptor_size(void)
{
    return 32;
}

/* These two return a structure, which amd64 writes through a hidden argument,
 * so each needs its own signature. */
static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY osvgpu_d3d12_opened_heap_sizes(
    D3D12DDI_HDEVICE device, const D3D12DDIARG_OPENHEAP_0003 *heap,
    D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session)
{
    osvgpu_umd_resource_desc desc;
    if (OSVGPU_INTERNAL_INTEROP_BACKING && osvgpu_d3d12_device_from(device) && !session.pDrvPrivate &&
        osvgpu_d3d12_open_layout(heap, &desc))
        return (D3D12DDI_HEAP_AND_RESOURCE_SIZES){.Heap = sizeof(struct osvgpu_d3d12_heap),
            .Resource = sizeof(struct osvgpu_d3d12_resource)};
    return (D3D12DDI_HEAP_AND_RESOURCE_SIZES){0};
}

/* Trial format for the linear clear target. Sampling, blending and
 * multisample features are still separate from this path. */
static void APIENTRY osvgpu_d3d12_check_format_support(D3D12DDI_HDEVICE device,
    DXGI_FORMAT format, UINT *support)
{
    (void)device;
    OSVGPU_D3D12_TRACE("D3D12 CheckFormatSupport enter format", format);
    if (support)
        *support = format == DXGI_FORMAT_R8G8B8A8_UNORM ?
            D3D12DDI_FORMAT_SUPPORT_RENDERTARGET : 0;
    OSVGPU_D3D12_TRACE("D3D12 CheckFormatSupport exit", support ? *support : 0);
}

static void APIENTRY osvgpu_d3d12_check_multisample(D3D12DDI_HDEVICE device,
    DXGI_FORMAT format, UINT samples, D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags,
    UINT *levels)
{
    (void)device;
    (void)format;
    OSVGPU_D3D12_TRACE("D3D12 CheckMultisampleQualityLevels enter format", format);
    OSVGPU_D3D12_TRACE("D3D12 CheckMultisampleQualityLevels samples", samples);
    OSVGPU_D3D12_TRACE("D3D12 CheckMultisampleQualityLevels flags", flags);
    if (levels)
        *levels = !flags && samples == 1;
    OSVGPU_D3D12_TRACE("D3D12 CheckMultisampleQualityLevels exit", levels ? *levels : 0);
}

static UINT APIENTRY osvgpu_d3d12_implicit_adapter_mask(D3D12DDI_HDEVICE device)
{
    (void)device;
    OSVGPU_D3D12_TRACE("D3D12 GetImplicitPhysicalAdapterMask enter", S_OK);
    OSVGPU_D3D12_TRACE("D3D12 GetImplicitPhysicalAdapterMask exit", 1);
    return 1;
}

static void APIENTRY osvgpu_d3d12_query_node_map(D3D12DDI_HDEVICE device, UINT nodes,
    UINT *map)
{
    (void)device;
    OSVGPU_D3D12_TRACE("D3D12 QueryNodeMap enter count", nodes);
    for (UINT node = 0; map && node < nodes; ++node)
        map[node] = node;
    OSVGPU_D3D12_TRACE("D3D12 QueryNodeMap exit", map ? S_OK : E_POINTER);
}

static HRESULT APIENTRY osvgpu_d3d12_extended_features(D3D12DDI_HDEVICE device,
    UINT32 *count, D3D12DDI_FEATURE_0020 *features)
{
    (void)device;
    (void)features;
    if (!count)
        return E_INVALIDARG;
    *count = 0;
    return S_OK;
}

static void osvgpu_d3d12_trace_slot(const char *table, SIZE_T offset)
{
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[96];
    snprintf(label, sizeof(label), "D3D12 unsupported %s offset=0x%zx", table, offset);
    OSVGPU_D3D12_TRACE(label, E_NOTIMPL);
#else
    (void)table;
    (void)offset;
#endif
}

/* These amd64 return values must use their own type rather than HRESULT.
 * The two larger struct returns are implemented explicitly above. */
#define OSVGPU_D3D12_VALUE(member, type, value) \
    static type APIENTRY osvgpu_d3d12_default_##member(void) \
    { \
        osvgpu_d3d12_trace_slot("DEVICE_CORE", offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0062, member)); \
        return value; \
    }
OSVGPU_D3D12_VALUE(pfnGetCPUDescriptorHandleForHeapStart, D3D12DDI_CPU_DESCRIPTOR_HANDLE, (D3D12DDI_CPU_DESCRIPTOR_HANDLE){0})
OSVGPU_D3D12_VALUE(pfnGetGPUDescriptorHandleForHeapStart, D3D12DDI_GPU_DESCRIPTOR_HANDLE, (D3D12DDI_GPU_DESCRIPTOR_HANDLE){0})
OSVGPU_D3D12_VALUE(pfnCheckResourceVirtualAddress, D3D12DDI_GPU_VIRTUAL_ADDRESS, 0)
OSVGPU_D3D12_VALUE(pfnGetPresentPrivateDriverDataSize, UINT, 0)
OSVGPU_D3D12_VALUE(pfnCheckResourceAllocationHandle, D3DKMT_HANDLE, 0)
OSVGPU_D3D12_VALUE(pfnCheckDriverMatchingIdentifier, D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS, D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE)
OSVGPU_D3D12_VALUE(pfnGetShaderIdentifier, void *, NULL)
OSVGPU_D3D12_VALUE(pfnGetShaderStackSize, UINT, 0)
OSVGPU_D3D12_VALUE(pfnGetPipelineStackSize, UINT, 0)
#undef OSVGPU_D3D12_VALUE

static void osvgpu_d3d12_trace_object(const char *operation, const void *handle,
    UINT64 tag, HRESULT status)
{
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[128];
    snprintf(label, sizeof(label), "D3D12 %s kind=%s handle=%p", operation,
        tag == OSVGPU_D3D12_ROOT_TAG ? "root" : osvgpu_d3d12_pipeline_kind(tag), handle);
    OSVGPU_D3D12_TRACE(label, status);
#else
    (void)operation;
    (void)handle;
    (void)tag;
    (void)status;
#endif
}

static UINT64 osvgpu_d3d12_pipeline_tag(const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *args)
{
    return args && args->hComputeShader.pDrvPrivate ?
        OSVGPU_D3D12_COMPUTE_PSO : OSVGPU_D3D12_GRAPHICS_PSO;
}

struct osvgpu_d3d12_shader {
    SIZE_T bytes;
    BYTE code[];
};

static SIZE_T APIENTRY osvgpu_d3d12_shader_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_SHADER_0026 *args)
{
    (void)device;
    const UINT *code = args ? args->pShaderCode : NULL;
    /* DXBC containers carry a byte count. Bare tokenized shaders carry a
     * DWORD count in their second token. The runtime validates bytecode. */
    SIZE_T bytes = !code ? 0 : code[0] == 0x43425844u ? code[6] : (SIZE_T)code[1] * 4;
    return sizeof(struct osvgpu_d3d12_shader) + bytes;
}

static void APIENTRY osvgpu_d3d12_create_shader(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_SHADER_0026 *args, D3D12DDI_HSHADER handle)
{
    struct osvgpu_d3d12_shader *shader = handle.pDrvPrivate;
    if (shader) {
        shader->bytes = osvgpu_d3d12_shader_size(device, args) - sizeof(*shader);
        if (shader->bytes)
            memcpy(shader->code, args->pShaderCode, shader->bytes);
    }
}

static SIZE_T APIENTRY osvgpu_d3d12_blend_size(D3D12DDI_HDEVICE device,
    const D3D12DDI_BLEND_DESC_0010 *args)
{
    (void)device;
    (void)args;
    return sizeof(D3D12DDI_BLEND_DESC_0010);
}

static void APIENTRY osvgpu_d3d12_create_blend(D3D12DDI_HDEVICE device,
    const D3D12DDI_BLEND_DESC_0010 *args, D3D12DDI_HBLENDSTATE handle)
{
    (void)device;
    if (args && handle.pDrvPrivate)
        memcpy(handle.pDrvPrivate, args, sizeof(*args));
}

static SIZE_T APIENTRY osvgpu_d3d12_raster_size(D3D12DDI_HDEVICE device,
    const D3D12DDI_RASTERIZER_DESC_0010 *args)
{
    (void)device;
    (void)args;
    return sizeof(D3D12DDI_RASTERIZER_DESC_0010);
}

static void APIENTRY osvgpu_d3d12_create_raster(D3D12DDI_HDEVICE device,
    const D3D12DDI_RASTERIZER_DESC_0010 *args, D3D12DDI_HRASTERIZERSTATE handle)
{
    (void)device;
    if (args && handle.pDrvPrivate)
        memcpy(handle.pDrvPrivate, args, sizeof(*args));
}

static SIZE_T APIENTRY osvgpu_d3d12_depth_size(D3D12DDI_HDEVICE device,
    const D3D12DDI_DEPTH_STENCIL_DESC_0025 *args)
{
    (void)device;
    (void)args;
    return sizeof(D3D12DDI_DEPTH_STENCIL_DESC_0025);
}

static void APIENTRY osvgpu_d3d12_create_depth(D3D12DDI_HDEVICE device,
    const D3D12DDI_DEPTH_STENCIL_DESC_0025 *args, D3D12DDI_HDEPTHSTENCILSTATE handle)
{
    (void)device;
    if (args && handle.pDrvPrivate)
        memcpy(handle.pDrvPrivate, args, sizeof(*args));
}

struct osvgpu_d3d12_pipeline {
    UINT64 tag;
    UINT sample_mask;
    DXGI_SAMPLE_DESC samples;
    D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE topology;
    UINT target_count;
    DXGI_FORMAT targets[8];
    D3D12DDI_BLEND_DESC_0010 blend;
    D3D12DDI_RASTERIZER_DESC_0010 raster;
    D3D12DDI_DEPTH_STENCIL_DESC_0025 depth;
    DXGI_FORMAT depth_format;
    SIZE_T vertex_bytes, pixel_bytes;
    BYTE shaders[];
};

static SIZE_T APIENTRY osvgpu_d3d12_pipeline_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *args)
{
    (void)device;
    osvgpu_d3d12_trace_object("CalcPrivatePipelineStateSize", NULL,
        osvgpu_d3d12_pipeline_tag(args), S_OK);
    const struct osvgpu_d3d12_shader *vs = args ? args->hVertexShader.pDrvPrivate : NULL;
    const struct osvgpu_d3d12_shader *ps = args ? args->hPixelShader.pDrvPrivate : NULL;
    return sizeof(struct osvgpu_d3d12_pipeline) + (vs ? vs->bytes : 0) + (ps ? ps->bytes : 0);
}

static HRESULT APIENTRY osvgpu_d3d12_create_pipeline(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *args, D3D12DDI_HPIPELINESTATE handle,
    D3D12DDI_HRTPIPELINESTATE runtime)
{
    (void)device;
    (void)runtime;
    const UINT64 tag = osvgpu_d3d12_pipeline_tag(args);
    const HRESULT status = handle.pDrvPrivate ? S_OK : E_OUTOFMEMORY;
    if (!args || args->NumRenderTargets > 8)
        return E_INVALIDARG;
    if (SUCCEEDED(status)) {
        struct osvgpu_d3d12_pipeline *pipeline = handle.pDrvPrivate;
        *pipeline = (struct osvgpu_d3d12_pipeline){
            .tag = tag, .sample_mask = args->SampleMask, .samples = args->SampleDesc,
            .topology = args->PrimitiveTopologyType, .target_count = args->NumRenderTargets,
            .depth_format = args->DSVFormat,
        };
        const struct osvgpu_d3d12_shader *vs = args->hVertexShader.pDrvPrivate;
        const struct osvgpu_d3d12_shader *ps = args->hPixelShader.pDrvPrivate;
        if (vs) {
            pipeline->vertex_bytes = vs->bytes;
            memcpy(pipeline->shaders, vs->code, vs->bytes);
        }
        if (ps) {
            pipeline->pixel_bytes = ps->bytes;
            memcpy(pipeline->shaders + pipeline->vertex_bytes, ps->code, ps->bytes);
        }
        if (args->hBlendState.pDrvPrivate)
            memcpy(&pipeline->blend, args->hBlendState.pDrvPrivate, sizeof(pipeline->blend));
        if (args->hRasterizerState.pDrvPrivate)
            memcpy(&pipeline->raster, args->hRasterizerState.pDrvPrivate, sizeof(pipeline->raster));
        if (args->hDepthStencilState.pDrvPrivate)
            memcpy(&pipeline->depth, args->hDepthStencilState.pDrvPrivate, sizeof(pipeline->depth));
        memcpy(pipeline->targets, args->RTVFormats, args->NumRenderTargets * sizeof(DXGI_FORMAT));
    }
    osvgpu_d3d12_trace_object("CreatePipelineState", handle.pDrvPrivate, tag, status);
    return status;
}

static void APIENTRY osvgpu_d3d12_destroy_pipeline(D3D12DDI_HDEVICE device,
    D3D12DDI_HPIPELINESTATE handle)
{
    (void)device;
#if OSVGPU_D3D12_TRACE_ENABLED
    osvgpu_d3d12_trace_object("DestroyPipelineState", handle.pDrvPrivate,
        osvgpu_d3d12_private_tag(handle.pDrvPrivate), S_OK);
#endif
    if (handle.pDrvPrivate)
        memset(handle.pDrvPrivate, 0, sizeof(struct osvgpu_d3d12_pipeline));
}

/* Keep the runtime-owned arrays in the root object's private allocation. */
struct osvgpu_d3d12_root {
    UINT64 tag;
    D3D12DDI_ROOT_SIGNATURE_0013 desc;
};

static SIZE_T APIENTRY osvgpu_d3d12_root_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *args)
{
    (void)device;
    const D3D12DDI_ROOT_SIGNATURE_0013 *desc = args ? args->pRootSignature_1_1 : NULL;
    if (!desc)
        return sizeof(UINT64); /* runtime bootstrap object */
    if (args->Version != D3D12DDI_ROOT_SIGNATURE_VERSION_1_1 || desc->NumParameters > 64 ||
        (desc->NumParameters && !desc->pRootParameters) ||
        (desc->NumStaticSamplers && !desc->pStaticSamplers))
        return 0;
    SIZE_T bytes = sizeof(struct osvgpu_d3d12_root) +
        desc->NumParameters * sizeof(D3D12DDI_ROOT_PARAMETER_0013) +
        desc->NumStaticSamplers * sizeof(D3D12DDI_STATIC_SAMPLER);
    for (UINT i = 0; i < desc->NumParameters; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013 *param = &desc->pRootParameters[i];
        if (param->ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            if (param->DescriptorTable.NumDescriptorRanges && !param->DescriptorTable.pDescriptorRanges)
                return 0;
            bytes += param->DescriptorTable.NumDescriptorRanges * sizeof(D3D12DDI_DESCRIPTOR_RANGE_0013);
        }
    }
    return bytes;
}

static HRESULT APIENTRY osvgpu_d3d12_create_root(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *args, D3D12DDI_HROOTSIGNATURE handle)
{
    if (!handle.pDrvPrivate || !osvgpu_d3d12_root_size(device, args))
        return E_OUTOFMEMORY;
    const UINT64 tag = OSVGPU_D3D12_ROOT_TAG;
    memcpy(handle.pDrvPrivate, &tag, sizeof(tag));
    if (!args || !args->pRootSignature_1_1)
        return S_OK;
    struct osvgpu_d3d12_root *root = handle.pDrvPrivate;
    root->desc = *args->pRootSignature_1_1;
    D3D12DDI_ROOT_PARAMETER_0013 *params = (void *)(root + 1);
    if (root->desc.NumParameters)
        memcpy(params, root->desc.pRootParameters, root->desc.NumParameters * sizeof(*params));
    root->desc.pRootParameters = params;
    D3D12DDI_STATIC_SAMPLER *samplers = (void *)(params + root->desc.NumParameters);
    if (root->desc.NumStaticSamplers)
        memcpy(samplers, root->desc.pStaticSamplers, root->desc.NumStaticSamplers * sizeof(*samplers));
    root->desc.pStaticSamplers = samplers;
    D3D12DDI_DESCRIPTOR_RANGE_0013 *ranges = (void *)(samplers + root->desc.NumStaticSamplers);
    for (UINT i = 0; i < root->desc.NumParameters; ++i) {
        if (params[i].ParameterType != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
            continue;
        D3D12DDI_ROOT_DESCRIPTOR_TABLE_0013 *table = &params[i].DescriptorTable;
        if (table->NumDescriptorRanges)
            memcpy(ranges, table->pDescriptorRanges, table->NumDescriptorRanges * sizeof(*ranges));
        table->pDescriptorRanges = ranges;
        ranges += table->NumDescriptorRanges;
    }
    osvgpu_d3d12_trace_object("CreateRootSignature", handle.pDrvPrivate, tag, S_OK);
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_root(D3D12DDI_HDEVICE device,
    D3D12DDI_HROOTSIGNATURE handle)
{
    (void)device;
    osvgpu_d3d12_trace_object("DestroyRootSignature", handle.pDrvPrivate, OSVGPU_D3D12_ROOT_TAG, S_OK);
    if (handle.pDrvPrivate)
        memset(handle.pDrvPrivate, 0, sizeof(UINT64));
}

/* The runtime owns the monitored fence. The UMD allocates no private state. */
static void APIENTRY osvgpu_d3d12_destroy_fence(D3D12DDI_HDEVICE device,
    D3D12DDI_HFENCE fence)
{
    (void)device;
    (void)fence;
}

static void osvgpu_d3d12_fill_core(D3D12DDI_DEVICE_FUNCS_CORE_0062 *core)
{
#define OSVGPU_D3D12_SLOT(member, function) do { \
        const void *pointer = (const void *)(function); \
        memcpy(&core->member, &pointer, sizeof(pointer)); \
    } while (0)
#define OSVGPU_D3D12_SIZE(member) OSVGPU_D3D12_SLOT(member, osvgpu_d3d12_object_size)
    OSVGPU_D3D12_SIZE(pfnCalcPrivateElementLayoutSize);
    core->pfnCalcPrivateBlendStateSize = osvgpu_d3d12_blend_size;
    core->pfnCreateBlendState = osvgpu_d3d12_create_blend;
    core->pfnCalcPrivateDepthStencilStateSize = osvgpu_d3d12_depth_size;
    core->pfnCreateDepthStencilState = osvgpu_d3d12_create_depth;
    core->pfnCalcPrivateRasterizerStateSize = osvgpu_d3d12_raster_size;
    core->pfnCreateRasterizerState = osvgpu_d3d12_create_raster;
    core->pfnCalcPrivateShaderSize = osvgpu_d3d12_shader_size;
    core->pfnCreateVertexShader = osvgpu_d3d12_create_shader;
    core->pfnCreatePixelShader = osvgpu_d3d12_create_shader;
    OSVGPU_D3D12_SIZE(pfnCalcPrivateGeometryShaderWithStreamOutput);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateTessellationShaderSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateFenceSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateDescriptorHeapSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateQueryHeapSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateCommandSignatureSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivatePipelineLibrarySize);
    OSVGPU_D3D12_SIZE(pfnCalcSerializedLibrarySize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateSchedulingGroupSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateMetaCommandSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateStateObjectSize);
#define OSVGPU_D3D12_REFUSE(member) OSVGPU_D3D12_SLOT(member, osvgpu_d3d12_cannot_create)
    OSVGPU_D3D12_REFUSE(pfnCreateDescriptorHeap);
    if (OSVGPU_INTERNAL_INTEROP_BACKING)
        core->pfnOpenHeapAndResource = osvgpu_d3d12_open_heap_resource;
    else
        OSVGPU_D3D12_REFUSE(pfnOpenHeapAndResource);
    OSVGPU_D3D12_REFUSE(pfnCreateQueryHeap);
    OSVGPU_D3D12_REFUSE(pfnCreateCommandSignature);
    OSVGPU_D3D12_REFUSE(pfnCreatePipelineLibrary);
    OSVGPU_D3D12_REFUSE(pfnCreateSchedulingGroup);
    OSVGPU_D3D12_REFUSE(pfnCreateMetaCommand);
    OSVGPU_D3D12_REFUSE(pfnCreateStateObject);
#undef OSVGPU_D3D12_REFUSE
    /* A fence is a monitored fence the runtime gets from the kernel; the driver
     * is told of it, and the runtime removes the device if it refuses. */
    OSVGPU_D3D12_SLOT(pfnCreateFence, osvgpu_d3d12_placeholder);
    core->pfnDestroyFence = osvgpu_d3d12_destroy_fence;
    OSVGPU_D3D12_SLOT(pfnMakeResident, osvgpu_d3d12_placeholder);
    OSVGPU_D3D12_SLOT(pfnGetDescriptorSizeInBytes, osvgpu_d3d12_descriptor_size);
    OSVGPU_D3D12_SLOT(pfnGetCPUDescriptorHandleForHeapStart, osvgpu_d3d12_default_pfnGetCPUDescriptorHandleForHeapStart);
    OSVGPU_D3D12_SLOT(pfnGetGPUDescriptorHandleForHeapStart, osvgpu_d3d12_default_pfnGetGPUDescriptorHandleForHeapStart);
    OSVGPU_D3D12_SLOT(pfnCheckResourceVirtualAddress, osvgpu_d3d12_default_pfnCheckResourceVirtualAddress);
    core->pfnGetImplicitPhysicalAdapterMask = osvgpu_d3d12_implicit_adapter_mask;
    OSVGPU_D3D12_SLOT(pfnGetPresentPrivateDriverDataSize, osvgpu_d3d12_default_pfnGetPresentPrivateDriverDataSize);
    OSVGPU_D3D12_SLOT(pfnCheckResourceAllocationHandle, osvgpu_d3d12_default_pfnCheckResourceAllocationHandle);
    OSVGPU_D3D12_SLOT(pfnCheckDriverMatchingIdentifier, osvgpu_d3d12_default_pfnCheckDriverMatchingIdentifier);
    OSVGPU_D3D12_SLOT(pfnGetShaderIdentifier, osvgpu_d3d12_default_pfnGetShaderIdentifier);
    OSVGPU_D3D12_SLOT(pfnGetShaderStackSize, osvgpu_d3d12_default_pfnGetShaderStackSize);
    OSVGPU_D3D12_SLOT(pfnGetPipelineStackSize, osvgpu_d3d12_default_pfnGetPipelineStackSize);
#undef OSVGPU_D3D12_SIZE
#undef OSVGPU_D3D12_SLOT
    core->pfnCalcPrivatePipelineStateSize = osvgpu_d3d12_pipeline_size;
    core->pfnCreatePipelineState = osvgpu_d3d12_create_pipeline;
    core->pfnDestroyPipelineState = osvgpu_d3d12_destroy_pipeline;
    core->pfnCalcPrivateRootSignatureSize = osvgpu_d3d12_root_size;
    core->pfnCreateRootSignature = osvgpu_d3d12_create_root;
    core->pfnDestroyRootSignature = osvgpu_d3d12_destroy_root;
    core->pfnCheckFormatSupport = osvgpu_d3d12_check_format_support;
    core->pfnCheckMultisampleQualityLevels = osvgpu_d3d12_check_multisample;
    core->pfnQueryNodeMap = osvgpu_d3d12_query_node_map;
    core->pfnCalcPrivateHeapAndResourceSizes = osvgpu_d3d12_heap_sizes;
    core->pfnCreateHeapAndResource = osvgpu_d3d12_create_heap_resource;
    core->pfnDestroyHeapAndResource = osvgpu_d3d12_destroy_heap_resource;
    core->pfnMapHeap = osvgpu_d3d12_map_heap;
    core->pfnUnmapHeap = osvgpu_d3d12_unmap_heap;
    core->pfnCheckResourceVirtualAddress = osvgpu_d3d12_resource_address;
    core->pfnCheckResourceAllocationHandle = osvgpu_d3d12_resource_allocation;
    core->pfnCheckResourceAllocationInfo = osvgpu_d3d12_check_allocation_info;
    core->pfnCheckExistingResourceAllocationInfo = osvgpu_d3d12_check_existing_allocation_info;
    core->pfnCheckSubresourceInfo = osvgpu_d3d12_check_subresource;
    core->pfnCalcPrivateOpenedHeapAndResourceSizes = osvgpu_d3d12_opened_heap_sizes;
    osvgpu_d3d12_fill_queue_slots(core);
}

/* The WDDM UMD here targets amd64. Void and HRESULT fallbacks can ignore
 * arguments. Command-list fallbacks still report a recording failure. */
#define OSVGPU_D3D12_STUB(table, slot) \
    static HRESULT APIENTRY osvgpu_d3d12_stub_##table##_##slot(void) \
    { \
        osvgpu_d3d12_trace_slot(#table, (slot) * sizeof(void *)); \
        return E_NOTIMPL; \
    }
#define OSVGPU_D3D12_LIST_STUB(table, slot) \
    static void APIENTRY osvgpu_d3d12_stub_##table##_##slot(D3D12DDI_HCOMMANDLIST list) \
    { \
        osvgpu_d3d12_trace_slot(#table, (slot) * sizeof(void *)); \
        osvgpu_d3d12_unsupported_command(list, (slot) * sizeof(void *)); \
    }
#define OSVGPU_D3D12_STUB_SLOT(table, slot) (const void *)osvgpu_d3d12_stub_##table##_##slot,

#define OSVGPU_D3D12_DEVICE_CORE_SLOTS(X) \
    X(DEVICE_CORE, 0) X(DEVICE_CORE, 1) X(DEVICE_CORE, 2) X(DEVICE_CORE, 3) \
    X(DEVICE_CORE, 4) X(DEVICE_CORE, 5) X(DEVICE_CORE, 6) X(DEVICE_CORE, 7) \
    X(DEVICE_CORE, 8) X(DEVICE_CORE, 9) X(DEVICE_CORE, 10) X(DEVICE_CORE, 11) \
    X(DEVICE_CORE, 12) X(DEVICE_CORE, 13) X(DEVICE_CORE, 14) X(DEVICE_CORE, 15) \
    X(DEVICE_CORE, 16) X(DEVICE_CORE, 17) X(DEVICE_CORE, 18) X(DEVICE_CORE, 19) \
    X(DEVICE_CORE, 20) X(DEVICE_CORE, 21) X(DEVICE_CORE, 22) X(DEVICE_CORE, 23) \
    X(DEVICE_CORE, 24) X(DEVICE_CORE, 25) X(DEVICE_CORE, 26) X(DEVICE_CORE, 27) \
    X(DEVICE_CORE, 28) X(DEVICE_CORE, 29) X(DEVICE_CORE, 30) X(DEVICE_CORE, 31) \
    X(DEVICE_CORE, 32) X(DEVICE_CORE, 33) X(DEVICE_CORE, 34) X(DEVICE_CORE, 35) \
    X(DEVICE_CORE, 36) X(DEVICE_CORE, 37) X(DEVICE_CORE, 38) X(DEVICE_CORE, 39) \
    X(DEVICE_CORE, 40) X(DEVICE_CORE, 41) X(DEVICE_CORE, 42) X(DEVICE_CORE, 43) \
    X(DEVICE_CORE, 44) X(DEVICE_CORE, 45) X(DEVICE_CORE, 46) X(DEVICE_CORE, 47) \
    X(DEVICE_CORE, 48) X(DEVICE_CORE, 49) X(DEVICE_CORE, 50) X(DEVICE_CORE, 51) \
    X(DEVICE_CORE, 52) X(DEVICE_CORE, 53) X(DEVICE_CORE, 54) X(DEVICE_CORE, 55) \
    X(DEVICE_CORE, 56) X(DEVICE_CORE, 57) X(DEVICE_CORE, 58) X(DEVICE_CORE, 59) \
    X(DEVICE_CORE, 60) X(DEVICE_CORE, 61) X(DEVICE_CORE, 62) X(DEVICE_CORE, 63) \
    X(DEVICE_CORE, 64) X(DEVICE_CORE, 65) X(DEVICE_CORE, 66) X(DEVICE_CORE, 67) \
    X(DEVICE_CORE, 68) X(DEVICE_CORE, 69) X(DEVICE_CORE, 70) X(DEVICE_CORE, 71) \
    X(DEVICE_CORE, 72) X(DEVICE_CORE, 73) X(DEVICE_CORE, 74) X(DEVICE_CORE, 75) \
    X(DEVICE_CORE, 76) X(DEVICE_CORE, 77) X(DEVICE_CORE, 78) X(DEVICE_CORE, 79) \
    X(DEVICE_CORE, 80) X(DEVICE_CORE, 81) X(DEVICE_CORE, 82) X(DEVICE_CORE, 83) \
    X(DEVICE_CORE, 84) X(DEVICE_CORE, 85) X(DEVICE_CORE, 86) X(DEVICE_CORE, 87) \
    X(DEVICE_CORE, 88) X(DEVICE_CORE, 89) X(DEVICE_CORE, 90) X(DEVICE_CORE, 91) \
    X(DEVICE_CORE, 92) X(DEVICE_CORE, 93) X(DEVICE_CORE, 94) X(DEVICE_CORE, 95) \
    X(DEVICE_CORE, 96) X(DEVICE_CORE, 97) X(DEVICE_CORE, 98) X(DEVICE_CORE, 99) \
    X(DEVICE_CORE, 100) X(DEVICE_CORE, 101) X(DEVICE_CORE, 102) X(DEVICE_CORE, 103) \
    X(DEVICE_CORE, 104) X(DEVICE_CORE, 105) X(DEVICE_CORE, 106) X(DEVICE_CORE, 107) \
    X(DEVICE_CORE, 108) X(DEVICE_CORE, 109) X(DEVICE_CORE, 110) X(DEVICE_CORE, 111) \
    X(DEVICE_CORE, 112) X(DEVICE_CORE, 113) X(DEVICE_CORE, 114)
OSVGPU_D3D12_DEVICE_CORE_SLOTS(OSVGPU_D3D12_STUB)
static const void *const osvgpu_d3d12_stubs_DEVICE_CORE[] = {
    OSVGPU_D3D12_DEVICE_CORE_SLOTS(OSVGPU_D3D12_STUB_SLOT)
};
#undef OSVGPU_D3D12_DEVICE_CORE_SLOTS

#define OSVGPU_D3D12_COMMAND_LIST_3D_SLOTS(X) \
    X(COMMAND_LIST_3D, 0) X(COMMAND_LIST_3D, 1) X(COMMAND_LIST_3D, 2) X(COMMAND_LIST_3D, 3) \
    X(COMMAND_LIST_3D, 4) X(COMMAND_LIST_3D, 5) X(COMMAND_LIST_3D, 6) X(COMMAND_LIST_3D, 7) \
    X(COMMAND_LIST_3D, 8) X(COMMAND_LIST_3D, 9) X(COMMAND_LIST_3D, 10) X(COMMAND_LIST_3D, 11) \
    X(COMMAND_LIST_3D, 12) X(COMMAND_LIST_3D, 13) X(COMMAND_LIST_3D, 14) X(COMMAND_LIST_3D, 15) \
    X(COMMAND_LIST_3D, 16) X(COMMAND_LIST_3D, 17) X(COMMAND_LIST_3D, 18) X(COMMAND_LIST_3D, 19) \
    X(COMMAND_LIST_3D, 20) X(COMMAND_LIST_3D, 21) X(COMMAND_LIST_3D, 22) X(COMMAND_LIST_3D, 23) \
    X(COMMAND_LIST_3D, 24) X(COMMAND_LIST_3D, 25) X(COMMAND_LIST_3D, 26) X(COMMAND_LIST_3D, 27) \
    X(COMMAND_LIST_3D, 28) X(COMMAND_LIST_3D, 29) X(COMMAND_LIST_3D, 30) X(COMMAND_LIST_3D, 31) \
    X(COMMAND_LIST_3D, 32) X(COMMAND_LIST_3D, 33) X(COMMAND_LIST_3D, 34) X(COMMAND_LIST_3D, 35) \
    X(COMMAND_LIST_3D, 36) X(COMMAND_LIST_3D, 37) X(COMMAND_LIST_3D, 38) X(COMMAND_LIST_3D, 39) \
    X(COMMAND_LIST_3D, 40) X(COMMAND_LIST_3D, 41) X(COMMAND_LIST_3D, 42) X(COMMAND_LIST_3D, 43) \
    X(COMMAND_LIST_3D, 44) X(COMMAND_LIST_3D, 45) X(COMMAND_LIST_3D, 46) X(COMMAND_LIST_3D, 47) \
    X(COMMAND_LIST_3D, 48) X(COMMAND_LIST_3D, 49) X(COMMAND_LIST_3D, 50) X(COMMAND_LIST_3D, 51) \
    X(COMMAND_LIST_3D, 52) X(COMMAND_LIST_3D, 53) X(COMMAND_LIST_3D, 54) X(COMMAND_LIST_3D, 55) \
    X(COMMAND_LIST_3D, 56) X(COMMAND_LIST_3D, 57) X(COMMAND_LIST_3D, 58) X(COMMAND_LIST_3D, 59) \
    X(COMMAND_LIST_3D, 60) X(COMMAND_LIST_3D, 61) X(COMMAND_LIST_3D, 62) X(COMMAND_LIST_3D, 63) \
    X(COMMAND_LIST_3D, 64) X(COMMAND_LIST_3D, 65) X(COMMAND_LIST_3D, 66)
OSVGPU_D3D12_COMMAND_LIST_3D_SLOTS(OSVGPU_D3D12_LIST_STUB)
static const void *const osvgpu_d3d12_stubs_COMMAND_LIST_3D[] = {
    OSVGPU_D3D12_COMMAND_LIST_3D_SLOTS(OSVGPU_D3D12_STUB_SLOT)
};
#undef OSVGPU_D3D12_COMMAND_LIST_3D_SLOTS

#define OSVGPU_D3D12_COMMAND_QUEUE_3D_SLOTS(X) \
    X(COMMAND_QUEUE_3D, 0) X(COMMAND_QUEUE_3D, 1) X(COMMAND_QUEUE_3D, 2) X(COMMAND_QUEUE_3D, 3) \
    X(COMMAND_QUEUE_3D, 4) X(COMMAND_QUEUE_3D, 5) X(COMMAND_QUEUE_3D, 6)
OSVGPU_D3D12_COMMAND_QUEUE_3D_SLOTS(OSVGPU_D3D12_STUB)
static const void *const osvgpu_d3d12_stubs_COMMAND_QUEUE_3D[] = {
    OSVGPU_D3D12_COMMAND_QUEUE_3D_SLOTS(OSVGPU_D3D12_STUB_SLOT)
};
#undef OSVGPU_D3D12_COMMAND_QUEUE_3D_SLOTS

#define OSVGPU_D3D12_DXGI_SLOTS(X) \
    X(DXGI, 0) X(DXGI, 1) X(DXGI, 2) X(DXGI, 3) \
    X(DXGI, 4) X(DXGI, 5) X(DXGI, 6) X(DXGI, 7) \
    X(DXGI, 8) X(DXGI, 9) X(DXGI, 10) X(DXGI, 11) \
    X(DXGI, 12) X(DXGI, 13) X(DXGI, 14) X(DXGI, 15) \
    X(DXGI, 16) X(DXGI, 17) X(DXGI, 18) X(DXGI, 19) \
    X(DXGI, 20) X(DXGI, 21) X(DXGI, 22) X(DXGI, 23) \
    X(DXGI, 24) X(DXGI, 25) X(DXGI, 26) X(DXGI, 27) \
    X(DXGI, 28) X(DXGI, 29) X(DXGI, 30) X(DXGI, 31)
OSVGPU_D3D12_DXGI_SLOTS(OSVGPU_D3D12_STUB)
static const void *const osvgpu_d3d12_stubs_DXGI[] = {
    OSVGPU_D3D12_DXGI_SLOTS(OSVGPU_D3D12_STUB_SLOT)
};
#undef OSVGPU_D3D12_DXGI_SLOTS

#define OSVGPU_D3D12_EXTENDED_FEATURES_SLOTS(X) \
    X(EXTENDED_FEATURES, 0) X(EXTENDED_FEATURES, 1) X(EXTENDED_FEATURES, 2) X(EXTENDED_FEATURES, 3)
OSVGPU_D3D12_EXTENDED_FEATURES_SLOTS(OSVGPU_D3D12_STUB)
static const void *const osvgpu_d3d12_stubs_EXTENDED_FEATURES[] = {
    OSVGPU_D3D12_EXTENDED_FEATURES_SLOTS(OSVGPU_D3D12_STUB_SLOT)
};
#undef OSVGPU_D3D12_EXTENDED_FEATURES_SLOTS

#undef OSVGPU_D3D12_STUB_SLOT
#undef OSVGPU_D3D12_LIST_STUB
#undef OSVGPU_D3D12_STUB

static HRESULT osvgpu_d3d12_init_table(D3D12DDI_HADAPTER adapter,
    D3D12DDI_TABLE_TYPE type, void *table, SIZE_T size, D3D12DDI_HRTTABLE rt_table)
{
    const void *const *stubs;
    SIZE_T stub_bytes;
#define OSVGPU_D3D12_TABLE(ddi_type, family) \
    case ddi_type: \
        stubs = osvgpu_d3d12_stubs_##family; \
        stub_bytes = sizeof(osvgpu_d3d12_stubs_##family); \
        break
    switch (type) {
    OSVGPU_D3D12_TABLE(D3D12DDI_TABLE_TYPE_DEVICE_CORE, DEVICE_CORE);
    OSVGPU_D3D12_TABLE(D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, COMMAND_LIST_3D);
    OSVGPU_D3D12_TABLE(D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, COMMAND_QUEUE_3D);
    OSVGPU_D3D12_TABLE(D3D12DDI_TABLE_TYPE_DXGI, DXGI);
    OSVGPU_D3D12_TABLE(D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES, EXTENDED_FEATURES);
    default:
        return E_NOTIMPL;
    }
#undef OSVGPU_D3D12_TABLE
    /* Type 8 has a 24-byte 0020 prefix and a 32-byte 0021 layout.
     * The runtime requests the latter even though the type name says 0020. */
    _Static_assert(sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0021) ==
        sizeof(osvgpu_d3d12_stubs_EXTENDED_FEATURES), "extended feature slots");
    if (!table || !size || size % sizeof(void *) || size > stub_bytes ||
        (type == D3D12DDI_TABLE_TYPE_DEVICE_CORE &&
         size != sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0062)) ||
        (type == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D &&
         size != sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062)) ||
        (type == D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES &&
         size != sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0020) &&
         size != sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0021)))
        return E_INVALIDARG;
    memcpy(table, stubs, size);
    if (type == D3D12DDI_TABLE_TYPE_DEVICE_CORE) {
        osvgpu_d3d12_fill_core(table);
    } else if (type == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D) {
        osvgpu_d3d12_fill_list_table(table);
        osvgpu_d3d12_update_list_table(adapter, rt_table);
    } else if (type == D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D) {
        osvgpu_d3d12_fill_queue_table(table, size);
    } else if (type == D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES) {
        ((D3D12DDI_EXTENDED_FEATURES_FUNCS_0020 *)table)->pfnGetSupportedExtendedFeatures =
            osvgpu_d3d12_extended_features;
    }
    return S_OK;
}

static HRESULT APIENTRY osvgpu_d3d12_fill_table(D3D12DDI_HADAPTER adapter,
    D3D12DDI_TABLE_TYPE type, void *table, SIZE_T size, UINT number, D3D12DDI_HRTTABLE rt_table)
{
    const HRESULT result = osvgpu_d3d12_init_table(adapter, type, table, size, rt_table);
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[160];
    snprintf(label, sizeof(label), "D3D12 FillDDITable type=%u size=%zu number=%u handle=%p",
        (unsigned)type, size, number, (void *)rt_table.handle);
    OSVGPU_D3D12_TRACE(label, result);
#else
    (void)number;
#endif
    return result;
}

#ifndef OSVGPU_D3D12_BUFFER_SPAN_DEFINED
/* No resources yet (card #29): a copy names no buffer this driver made, so
 * every copy fails its list. Card #29's resources define this instead. */
static BOOL osvgpu_d3d12_buffer_span(struct osvgpu_d3d12_device *device,
    D3D12DDI_HRESOURCE resource, struct osvgpu_d3d12_span *span)
{
    (void)device;
    (void)resource;
    (void)span;
    return FALSE;
}
#endif
