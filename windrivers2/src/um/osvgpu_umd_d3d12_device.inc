/* D3D12 capability answers, device creation and the DDI tables, compiled with
 * OSVGPU_INTERNAL_D3D12.
 *
 * A feature level 11_0 device can be created and released, and it has command
 * queues, pools, recorders and lists (osvgpu_umd_d3d12_queue.inc). While it
 * creates a device the runtime builds private state objects of its own.
 * The direct list supports the position-only RGBA8 draw and linear copy paths. */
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
    SRWLOCK buffer_lock;
    struct osvgpu_d3d12_resource *buffers;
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

#ifndef OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
#define OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES 0
#endif

struct osvgpu_d3d12_root {
    UINT64 tag;
    D3D12DDI_ROOT_SIGNATURE_0013 desc;
};

#include "osvgpu_umd_d3d12_queue.inc"
#include "osvgpu_umd_d3d12_resource.inc"
#include "osvgpu/draw.h"
#include "osvgpu_umd_d3d12_target.inc"
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
#include "osvgpu_umd_d3d12_texture_copy.inc"
#endif
#include "osvgpu_umd_d3d12_query.inc"
#include "osvgpu_umd_d3d12_views.inc"
#include "osvgpu_umd_d3d12_indirect.inc"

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
        options->TiledResourcesTier = D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED;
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

/* Refuses an object type without an implementation. */
static HRESULT APIENTRY osvgpu_d3d12_cannot_create(void)
{
    return E_NOTIMPL;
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

static UINT APIENTRY osvgpu_d3d12_descriptor_size(D3D12DDI_HDEVICE device,
    D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
    (void)device;
    return (UINT)type < D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES ? 32 : 0;
}

/* These two return a structure, which amd64 writes through a hidden argument,
 * so each needs its own signature. */
static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY osvgpu_d3d12_opened_heap_sizes(
    D3D12DDI_HDEVICE device, const D3D12DDIARG_OPENHEAP_0003 *heap,
    D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session)
{
    (void)device;
    if (!heap || session.pDrvPrivate || heap->NumAllocations != 1)
        return (D3D12DDI_HEAP_AND_RESOURCE_SIZES){0};
    return (D3D12DDI_HEAP_AND_RESOURCE_SIZES){sizeof(struct osvgpu_d3d12_heap),
        sizeof(struct osvgpu_d3d12_resource)};
}

/* Trial format for the linear clear target. Sampling, blending and
 * multisample features are still separate from this path. */
static void APIENTRY osvgpu_d3d12_check_format_support(D3D12DDI_HDEVICE device,
    DXGI_FORMAT format, UINT *support)
{
    (void)device;
    OSVGPU_D3D12_TRACE("D3D12 CheckFormatSupport enter format", format);
    if (support) {
        *support = 0;
        if (osvgpu_d3d12_color_format(format)) {
            *support = D3D12DDI_FORMAT_SUPPORT_RENDERTARGET | D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
            if (format != DXGI_FORMAT_R32_FLOAT) *support |= D3D12DDI_FORMAT_SUPPORT_BLENDABLE;
        }
        if (OSVGPU_ESCAPE_FORMAT_IS_RGBA8(format)) *support |= D3D12DDI_FORMAT_SUPPORT_DISPLAY;
        if (format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R32G32_FLOAT || format == DXGI_FORMAT_R32G32B32_FLOAT ||
            format == DXGI_FORMAT_R32G32B32A32_FLOAT) *support |= D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
    }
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

#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"
#include "osvgpu_umd_compiler_loader.inc"

struct osvgpu_d3d12_shader {
    BOOL signatures_valid;
    UINT input_count, output_count;
    struct osvgpu_compiler_signature inputs[32], outputs[32];
    SIZE_T bytes;
    BYTE code[];
};

#include "osvgpu_umd_d3d12_program.inc"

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
        memset(shader, 0, sizeof(*shader));
        const D3D12DDIARG_STAGE_IO_SIGNATURES *io = args ? args->IOSignatures.Standard : NULL;
        if (io && io->NumInputSignatureEntries <= 32 && io->NumOutputSignatureEntries <= 32 &&
            (!io->NumInputSignatureEntries || io->pInputSignature) &&
            (!io->NumOutputSignatureEntries || io->pOutputSignature)) {
            shader->input_count = io->NumInputSignatureEntries;
            shader->output_count = io->NumOutputSignatureEntries;
            osvgpu_d3d12_save_signature(shader->inputs, io->pInputSignature, shader->input_count);
            osvgpu_d3d12_save_signature(shader->outputs, io->pOutputSignature, shader->output_count);
            shader->signatures_valid = TRUE;
        }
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

struct osvgpu_d3d12_element_layout {
    UINT count;
    D3D12DDIARG_INPUT_ELEMENT_DESC elements[32];
};

static SIZE_T APIENTRY osvgpu_d3d12_element_layout_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *args)
{
    (void)device;
    (void)args;
    return sizeof(struct osvgpu_d3d12_element_layout);
}

static void APIENTRY osvgpu_d3d12_create_element_layout(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *args, D3D12DDI_HELEMENTLAYOUT handle)
{
    (void)device;
    struct osvgpu_d3d12_element_layout *layout = handle.pDrvPrivate;
    if (!layout)
        return;
    layout->count = args ? args->NumElements : 0;
    if (!layout->count)
        return;
    if (!args->pVertexElements || layout->count > ARRAYSIZE(layout->elements)) {
        layout->count = UINT_MAX;
        return;
    }
    memcpy(layout->elements, args->pVertexElements, layout->count * sizeof(layout->elements[0]));
}

struct osvgpu_d3d12_pipeline {
    UINT64 tag;
    struct osvgpu_d3d12_program vertex, pixel;
    struct osvgpu_d3d12_heap_backing *compute_code;
    UINT store_offset;
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    BOOL static_store, unsupported_compute;
    UINT store_value;
#endif
    struct osvgpu_d3d12_element_layout layout;
    UINT sample_mask;
    DXGI_SAMPLE_DESC samples;
    D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE topology;
    UINT target_count;
    DXGI_FORMAT targets[8];
    D3D12DDI_BLEND_DESC_0010 blend;
    D3D12DDI_RASTERIZER_DESC_0010 raster;
    D3D12DDI_DEPTH_STENCIL_DESC_0025 depth;
    DXGI_FORMAT depth_format;
    D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut;
    SIZE_T vertex_bytes, pixel_bytes, compute_bytes;
    BYTE shaders[];
};

/* Keep the runtime-owned arrays in the root object's private allocation. */

#include "osvgpu_umd_d3d12_draw.inc"
#include "osvgpu_umd_d3d12_dispatch.inc"

static SIZE_T APIENTRY osvgpu_d3d12_pipeline_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *args)
{
    (void)device;
    osvgpu_d3d12_trace_object("CalcPrivatePipelineStateSize", NULL,
        osvgpu_d3d12_pipeline_tag(args), S_OK);
    const struct osvgpu_d3d12_shader *vs = args ? args->hVertexShader.pDrvPrivate : NULL;
    const struct osvgpu_d3d12_shader *ps = args ? args->hPixelShader.pDrvPrivate : NULL;
    const struct osvgpu_d3d12_shader *cs = args ? args->hComputeShader.pDrvPrivate : NULL;
    return sizeof(struct osvgpu_d3d12_pipeline) + (vs ? vs->bytes : 0) +
        (ps ? ps->bytes : 0) + (cs ? cs->bytes : 0);
}

static HRESULT APIENTRY osvgpu_d3d12_create_pipeline(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *args, D3D12DDI_HPIPELINESTATE handle,
    D3D12DDI_HRTPIPELINESTATE runtime)
{
    (void)device;
    (void)runtime;
    const UINT64 tag = osvgpu_d3d12_pipeline_tag(args);
    const HRESULT status = handle.pDrvPrivate ? S_OK : E_INVALIDARG;
    if (!args || args->NumRenderTargets > 8 || args->NodeMask > 1)
        return E_INVALIDARG;
    if (args->LibraryReference.hLibrary.pDrvPrivate || args->hDomainShader.pDrvPrivate ||
        args->hHullShader.pDrvPrivate || args->hGeometryShader.pDrvPrivate ||
        args->ViewInstancingDesc.ViewInstanceCount)
        return E_NOTIMPL;
    const struct osvgpu_d3d12_element_layout *layout = args->hElementLayout.pDrvPrivate;
    if (layout && layout->count > ARRAYSIZE(layout->elements))
        return E_INVALIDARG;
    if (SUCCEEDED(status)) {
        struct osvgpu_d3d12_pipeline *pipeline = handle.pDrvPrivate;
        *pipeline = (struct osvgpu_d3d12_pipeline){
            .tag = tag, .sample_mask = args->SampleMask, .samples = args->SampleDesc,
            .topology = args->PrimitiveTopologyType, .target_count = args->NumRenderTargets,
            .depth_format = args->DSVFormat, .strip_cut = args->IBStripCutValue,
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
        const struct osvgpu_d3d12_shader *cs = args->hComputeShader.pDrvPrivate;
        if (cs) {
            pipeline->compute_bytes = cs->bytes;
            memcpy(pipeline->shaders + pipeline->vertex_bytes + pipeline->pixel_bytes,
                cs->code, cs->bytes);
        }
        if (tag == OSVGPU_D3D12_COMPUTE_PSO) {
            HRESULT hr = osvgpu_d3d12_compile_store(osvgpu_d3d12_device_from(device), cs, pipeline);
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
            if (hr == DXGI_ERROR_UNSUPPORTED && cs) {
                UINT n = 0;
                const UINT *code = osvgpu_d3d12_tokens(cs, &n);
                if (code && n >= 2 && code[0] == 0x50050 && !osvgpu_shader_validate_framing(code, n)) {
                    pipeline->unsupported_compute = TRUE;
                    return S_OK;
                }
            }
#endif
            return hr;
        }
        if (layout && layout->count) {
            pipeline->layout.count = layout->count;
            memcpy(pipeline->layout.elements, layout->elements,
                layout->count * sizeof(layout->elements[0]));
        }
        if (args->hBlendState.pDrvPrivate)
            memcpy(&pipeline->blend, args->hBlendState.pDrvPrivate, sizeof(pipeline->blend));
        if (args->hRasterizerState.pDrvPrivate)
            memcpy(&pipeline->raster, args->hRasterizerState.pDrvPrivate, sizeof(pipeline->raster));
        if (args->hDepthStencilState.pDrvPrivate)
            memcpy(&pipeline->depth, args->hDepthStencilState.pDrvPrivate, sizeof(pipeline->depth));
        if (pipeline->layout.count && pipeline->layout.count <= 32 &&
            vs && ps && vs->bytes && ps->bytes && vs->signatures_valid && ps->signatures_valid &&
            args->PrimitiveTopologyType == D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE &&
            args->NumRenderTargets >= 1 && args->NumRenderTargets <= 2) {
            HRESULT hr = osvgpu_d3d12_compile_pair(osvgpu_d3d12_device_from(device), vs, ps,
                &pipeline->vertex, &pipeline->pixel);
            if (FAILED(hr)) {
                if (pipeline->vertex.image) osvgpu_d3d12_release_backing(pipeline->vertex.image);
                if (pipeline->pixel.image) osvgpu_d3d12_release_backing(pipeline->pixel.image);
                memset(pipeline, 0, sizeof(*pipeline));
                return hr;
            }
        }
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
    struct osvgpu_d3d12_pipeline *pipeline = handle.pDrvPrivate;
    if (pipeline) {
        if (pipeline->compute_code) osvgpu_d3d12_release_backing(pipeline->compute_code);
        if (pipeline->vertex.image) osvgpu_d3d12_release_backing(pipeline->vertex.image);
        if (pipeline->pixel.image) osvgpu_d3d12_release_backing(pipeline->pixel.image);
        memset(pipeline, 0, sizeof(*pipeline));
    }
}

static SIZE_T APIENTRY osvgpu_d3d12_root_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *args)
{
    (void)device;
    if (args && (args->NodeMask > 1 ||
        (args->Version && args->Version != D3D12DDI_ROOT_SIGNATURE_VERSION_1_1)))
        return 0;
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
    UINT budget = 64;
    for (UINT i = 0; i < desc->NumParameters; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013 *param = &desc->pRootParameters[i];
        UINT cost;
        switch (param->ParameterType) {
        case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
            if (!param->DescriptorTable.NumDescriptorRanges || !param->DescriptorTable.pDescriptorRanges)
                return 0;
            if (param->DescriptorTable.NumDescriptorRanges >
                (SIZE_MAX - bytes) / sizeof(D3D12DDI_DESCRIPTOR_RANGE_0013))
                return 0;
            bytes += (SIZE_T)param->DescriptorTable.NumDescriptorRanges * sizeof(D3D12DDI_DESCRIPTOR_RANGE_0013);
            cost = 1;
            break;
        case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            cost = param->Constants.Num32BitValues;
            break;
        case D3D12DDI_ROOT_PARAMETER_TYPE_CBV:
        case D3D12DDI_ROOT_PARAMETER_TYPE_SRV:
        case D3D12DDI_ROOT_PARAMETER_TYPE_UAV:
            cost = 2;
            break;
        default:
            return 0;
        }
        if (!cost || cost > budget ||
            (UINT)param->ShaderVisibility > D3D12DDI_SHADER_VISIBILITY_PIXEL)
            return 0;
        budget -= cost;
    }
    return bytes;
}

static HRESULT APIENTRY osvgpu_d3d12_create_root(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *args, D3D12DDI_HROOTSIGNATURE handle)
{
    if (!args || !handle.pDrvPrivate)
        return E_INVALIDARG;
    if (args->Version == D3D12DDI_ROOT_SIGNATURE_VERSION_1_2)
        return E_NOTIMPL;
    if (!osvgpu_d3d12_root_size(device, args))
        return E_INVALIDARG;
    const UINT64 tag = (args && args->pRootSignature_1_1) ? OSVGPU_D3D12_ROOT_TAG : ~OSVGPU_D3D12_ROOT_TAG;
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
    core->pfnCalcPrivateElementLayoutSize = osvgpu_d3d12_element_layout_size;
    core->pfnCreateElementLayout = osvgpu_d3d12_create_element_layout;
    core->pfnCalcPrivateBlendStateSize = osvgpu_d3d12_blend_size;
    core->pfnCreateBlendState = osvgpu_d3d12_create_blend;
    core->pfnCalcPrivateDepthStencilStateSize = osvgpu_d3d12_depth_size;
    core->pfnCreateDepthStencilState = osvgpu_d3d12_create_depth;
    core->pfnCalcPrivateRasterizerStateSize = osvgpu_d3d12_raster_size;
    core->pfnCreateRasterizerState = osvgpu_d3d12_create_raster;
    core->pfnCalcPrivateShaderSize = osvgpu_d3d12_shader_size;
    core->pfnCreateVertexShader = osvgpu_d3d12_create_shader;
    core->pfnCreateComputeShader = osvgpu_d3d12_create_shader;
    core->pfnCreatePixelShader = osvgpu_d3d12_create_shader;
    core->pfnCreateComputeShader = osvgpu_d3d12_create_shader;
    OSVGPU_D3D12_SIZE(pfnCalcPrivateGeometryShaderWithStreamOutput);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateTessellationShaderSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateFenceSize);
    core->pfnCalcPrivateQueryHeapSize = osvgpu_d3d12_query_size;
    core->pfnCalcPrivateCommandSignatureSize = osvgpu_d3d12_command_signature_size;
    OSVGPU_D3D12_SIZE(pfnCalcPrivatePipelineLibrarySize);
    OSVGPU_D3D12_SIZE(pfnCalcSerializedLibrarySize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateSchedulingGroupSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateMetaCommandSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateStateObjectSize);
#define OSVGPU_D3D12_REFUSE(member) OSVGPU_D3D12_SLOT(member, osvgpu_d3d12_cannot_create)
    core->pfnOpenHeapAndResource = osvgpu_d3d12_open_surface;
    core->pfnCreateQueryHeap = osvgpu_d3d12_query_create;
    core->pfnDestroyQueryHeap = osvgpu_d3d12_query_destroy;
    core->pfnCreateCommandSignature = osvgpu_d3d12_create_command_signature;
    core->pfnDestroyCommandSignature = osvgpu_d3d12_destroy_command_signature;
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
    core->pfnGetDescriptorSizeInBytes = osvgpu_d3d12_descriptor_size;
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
    core->pfnCalcPrivateDescriptorHeapSize = osvgpu_d3d12_descriptor_heap_size;
    core->pfnCreateDescriptorHeap = osvgpu_d3d12_create_descriptor_heap;
    core->pfnDestroyDescriptorHeap = osvgpu_d3d12_destroy_descriptor_heap;
    core->pfnGetCPUDescriptorHandleForHeapStart = osvgpu_d3d12_cpu_start;
    core->pfnGetGPUDescriptorHandleForHeapStart = osvgpu_d3d12_gpu_start;
    core->pfnCreateShaderResourceView = osvgpu_d3d12_create_srv;
    core->pfnCreateConstantBufferView = osvgpu_d3d12_create_cbv;
    core->pfnCopyDescriptors = osvgpu_d3d12_copy_descriptors;
    core->pfnCopyDescriptorsSimple = osvgpu_d3d12_copy_descriptors_simple;
    core->pfnCreateSampler = osvgpu_d3d12_create_sampler;
    core->pfnCreateDepthStencilView = osvgpu_d3d12_create_dsv;
    core->pfnCreateRenderTargetView = osvgpu_d3d12_create_rtv;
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
        D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 *list = table;
        osvgpu_d3d12_fill_list_table(list);
        list->pfnDrawIndexedInstanced = osvgpu_d3d12_draw_indexed;
        list->pfnDispatch = osvgpu_d3d12_dispatch;
        list->pfnExecuteIndirect = osvgpu_d3d12_execute_indirect;
        list->pfnBeginQuery = osvgpu_d3d12_query_begin;
        list->pfnEndQuery = osvgpu_d3d12_query_end;
        list->pfnResolveQueryData = osvgpu_d3d12_query_resolve;
        list->pfnPresent = osvgpu_d3d12_present;
        list->pfnDrawInstanced = osvgpu_d3d12_draw;
        list->pfnOMSetRenderTargets = osvgpu_d3d12_set_targets;
        list->pfnClearDepthStencilView = osvgpu_d3d12_clear_dsv;
        list->pfnClearRenderTargetView = osvgpu_d3d12_clear_rtv;
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
        list->pfnCopyTextureRegion = osvgpu_d3d12_copy_texture_region;
#else
        list->pfnCopyTextureRegion = osvgpu_d3d12_copy_texture;
#endif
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
