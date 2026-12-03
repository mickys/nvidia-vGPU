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
    memset(args->pData, 0, args->DataSize);
    if (args->Type == D3D12DDICAPS_TYPE_3DPIPELINESUPPORT &&
        args->DataSize >= sizeof(D3D12DDI_3DPIPELINELEVEL)) {
        *(D3D12DDI_3DPIPELINELEVEL *)args->pData = D3D12DDI_3DPIPELINELEVEL_11_0;
    } else if (args->Type == D3D12DDICAPS_TYPE_D3D12_OPTIONS &&
        args->DataSize >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0052)) {
        D3D12DDI_D3D12_OPTIONS_DATA_0052 *options = args->pData;
        options->ResourceBindingTier = D3D12DDI_RESOURCE_BINDING_TIER_1;
        options->ResourceHeapTier = D3D12DDI_RESOURCE_HEAP_TIER_1;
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
    /* The callbacks are checked where they are needed, by queue and list
     * creation: the device itself calls none. */
    struct osvgpu_d3d12_device *device = args->hDrvDevice.pDrvPrivate;
    *device = (struct osvgpu_d3d12_device){
        .magic = OSVGPU_D3D12_DEVICE_MAGIC,
        .runtime_device = args->hRTDevice.handle,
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

/* Functions of any signature: on amd64 the caller owns the arguments, so one
 * body serves every slot that returns a status, a pointer-sized value or
 * nothing. */
static HRESULT APIENTRY osvgpu_d3d12_not_implemented(void)
{
    return E_NOTIMPL;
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
    (void)device; (void)heap; (void)session;
    return (D3D12DDI_HEAP_AND_RESOURCE_SIZES){0};
}

/* Trial format for the linear clear target. Sampling, blending and
 * multisample features are still separate from this path. */
static void APIENTRY osvgpu_d3d12_check_format_support(D3D12DDI_HDEVICE device,
    DXGI_FORMAT format, UINT *support)
{
    (void)device;
    if (support)
        *support = format == DXGI_FORMAT_R8G8B8A8_UNORM ?
            D3D12DDI_FORMAT_SUPPORT_RENDERTARGET : 0;
}

static void APIENTRY osvgpu_d3d12_check_multisample(D3D12DDI_HDEVICE device,
    DXGI_FORMAT format, UINT samples, D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags,
    UINT *levels)
{
    (void)device;
    (void)format;
    if (levels)
        *levels = !flags && samples == 1;
}

static void APIENTRY osvgpu_d3d12_query_node_map(D3D12DDI_HDEVICE device, UINT nodes,
    UINT *map)
{
    (void)device;
    for (UINT node = 0; map && node < nodes; ++node)
        map[node] = node;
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

static void osvgpu_d3d12_fill_core(D3D12DDI_DEVICE_FUNCS_CORE_0062 *core)
{
#define OSVGPU_D3D12_SLOT(member, function) do { \
        const void *pointer = (const void *)(function); \
        memcpy(&core->member, &pointer, sizeof(pointer)); \
    } while (0)
#define OSVGPU_D3D12_SIZE(member) OSVGPU_D3D12_SLOT(member, osvgpu_d3d12_object_size)
    OSVGPU_D3D12_SIZE(pfnCalcPrivateElementLayoutSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateBlendStateSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateDepthStencilStateSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateRasterizerStateSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateShaderSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateGeometryShaderWithStreamOutput);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateTessellationShaderSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivatePipelineStateSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateFenceSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateDescriptorHeapSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateRootSignatureSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateQueryHeapSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateCommandSignatureSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivatePipelineLibrarySize);
    OSVGPU_D3D12_SIZE(pfnCalcSerializedLibrarySize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateSchedulingGroupSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateMetaCommandSize);
    OSVGPU_D3D12_SIZE(pfnCalcPrivateStateObjectSize);
#define OSVGPU_D3D12_REFUSE(member) OSVGPU_D3D12_SLOT(member, osvgpu_d3d12_cannot_create)
    OSVGPU_D3D12_REFUSE(pfnCreateDescriptorHeap);
    OSVGPU_D3D12_REFUSE(pfnOpenHeapAndResource);
    OSVGPU_D3D12_REFUSE(pfnCreateQueryHeap);
    OSVGPU_D3D12_REFUSE(pfnCreateCommandSignature);
    OSVGPU_D3D12_REFUSE(pfnCreatePipelineLibrary);
    OSVGPU_D3D12_REFUSE(pfnCreateSchedulingGroup);
    OSVGPU_D3D12_REFUSE(pfnCreateMetaCommand);
    OSVGPU_D3D12_REFUSE(pfnCreateStateObject);
#undef OSVGPU_D3D12_REFUSE
    OSVGPU_D3D12_SLOT(pfnCreateRootSignature, osvgpu_d3d12_placeholder);
    OSVGPU_D3D12_SLOT(pfnCreatePipelineState, osvgpu_d3d12_placeholder);
    /* A fence is a monitored fence the runtime gets from the kernel; the driver
     * is told of it, and the runtime removes the device if it refuses. */
    OSVGPU_D3D12_SLOT(pfnCreateFence, osvgpu_d3d12_placeholder);
    OSVGPU_D3D12_SLOT(pfnMakeResident, osvgpu_d3d12_placeholder);
    OSVGPU_D3D12_SLOT(pfnGetDescriptorSizeInBytes, osvgpu_d3d12_descriptor_size);
#undef OSVGPU_D3D12_SIZE
#undef OSVGPU_D3D12_SLOT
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

static HRESULT APIENTRY osvgpu_d3d12_fill_table(D3D12DDI_HADAPTER adapter,
    D3D12DDI_TABLE_TYPE type, void *table, SIZE_T size, UINT number, D3D12DDI_HRTTABLE rt_table)
{
    (void)adapter;
    (void)number;
    (void)rt_table;
    switch (type) {
    case D3D12DDI_TABLE_TYPE_DEVICE_CORE:
    case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D:
    case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D:
    case D3D12DDI_TABLE_TYPE_DXGI:
    case D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES:
        break;
    default:
        return E_NOTIMPL;
    }
    if (!table || !size || size % sizeof(void *) ||
        (type == D3D12DDI_TABLE_TYPE_DEVICE_CORE &&
         size != sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0062)))
        return E_INVALIDARG;
    const void *const stub = (const void *)osvgpu_d3d12_not_implemented;
    for (SIZE_T offset = 0; offset < size; offset += sizeof(stub))
        memcpy((char *)table + offset, &stub, sizeof(stub));
    if (type == D3D12DDI_TABLE_TYPE_DEVICE_CORE)
        osvgpu_d3d12_fill_core(table);
    else if (type == D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D)
        osvgpu_d3d12_fill_list_table(table, size);
    else if (type == D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D)
        osvgpu_d3d12_fill_queue_table(table, size);
    else if (type == D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES)
        ((D3D12DDI_EXTENDED_FEATURES_FUNCS_0020 *)table)->pfnGetSupportedExtendedFeatures =
            osvgpu_d3d12_extended_features;
    return S_OK;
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
