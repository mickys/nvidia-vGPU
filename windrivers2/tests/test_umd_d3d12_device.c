/* The D3D12 adapter, device, queues and command lists built with
 * OSVGPU_INTERNAL_D3D12, called the way the runtime calls them. The sources are
 * included, so the shipped DLL keeps the switch off. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <d3d12umddi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"
#include "osvgpu/escape.h"

/* The queue's trace lines (card #29): how many, and the last refusal. */
static int trace_lines;
static char trace_refusal[96];
static char trace_close[96];
static HRESULT trace_close_status;
static char trace_pipeline[144];
static void test_trace(const char *label, HRESULT value)
{
    ++trace_lines;
    if (!strncmp(label, "D3D12 queue refused", 19))
        snprintf(trace_refusal, sizeof(trace_refusal), "%s", label);
    if (!strncmp(label, "D3D12 list SetPipelineState ", sizeof("D3D12 list SetPipelineState ") - 1))
        snprintf(trace_pipeline, sizeof(trace_pipeline), "%s", label);
    if (!strncmp(label, "D3D12 list Close", sizeof("D3D12 list Close") - 1)) {
        snprintf(trace_close, sizeof(trace_close), "%s", label);
        trace_close_status = value;
    }
}
#define OSVGPU_D3D12_TRACE(label, value) test_trace((label), (HRESULT)(value))

#define OSVGPU_INTERNAL_D3D12 1
/* The copy escape's trace lines (card #264), recorded by the queue tests. */
static void test_copy_trace(const char *label, UINT value);
#define OSVGPU_D3D12_COPY_TRACE(label, value) test_copy_trace((label), (UINT)(value))
#include "../src/um/osvgpu_umd_d3d12.inc"

#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } \
} while (0)

static HRESULT caps(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter,
    D3D12DDICAPS_TYPE type, void *data, UINT size)
{
    const D3D12DDIARG_GETCAPS args = {.Type = type, .pData = data, .DataSize = size};
    return funcs->pfnGetCaps(adapter, &args);
}

static int within(UINT value, UINT limit)
{
    return value && !(value & (value - 1)) && value <= limit;
}

static int every_slot_set(const void *table, size_t size)
{
    for (size_t offset = 0; offset < size; offset += sizeof(void *)) {
        const void *pointer;
        memcpy(&pointer, (const char *)table + offset, sizeof(pointer));
        if (!pointer)
            return 0;
    }
    return 1;
}

static int check_caps(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter)
{
    D3D12DDI_3DPIPELINELEVEL level = 0;
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, &level, sizeof(level)) == S_OK);
    CHECK(level == D3D12DDI_3DPIPELINELEVEL_11_0);
    D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 support = {D3D12DDI_3DPIPELINELEVEL_12_2, 0};
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1, &support,
        sizeof(support)) == S_OK);
    CHECK(support.HighestRuntimeSupportedFeatureLevel == D3D12DDI_3DPIPELINELEVEL_12_2 &&
          support.MaximumDriverSupportedFeatureLevel == D3D12DDI_3DPIPELINELEVEL_11_0);

    UINT count = 0;
    D3D12DDI_SHADER_MODEL model = 0;
    D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 models = {&count, NULL};
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &models,
        sizeof(models)) == S_OK && count == 1);
    models.pShaderModelsSupported = &model;
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &models,
        sizeof(models)) == S_OK && model == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);

    D3D12DDI_D3D12_OPTIONS_DATA_0052 options;
    memset(&options, 0xa5, sizeof(options));
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_D3D12_OPTIONS, &options,
        sizeof(options)) == S_OK);
    CHECK(options.ResourceBindingTier == D3D12DDI_RESOURCE_BINDING_TIER_1 &&
          options.ResourceHeapTier == D3D12DDI_RESOURCE_HEAP_TIER_1 &&
          !options.TiledResourcesTier && !options.OutputMergerLogicOp);

    D3D12DDI_SHADER_CAPS_0042 shader;
    memset(&shader, 0xa5, sizeof(shader));
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_SHADER, &shader, sizeof(shader)) == S_OK);
    CHECK(shader.WaveLaneCountMin == 32 && shader.WaveLaneCountMax == 32 &&
          shader.TotalLaneCount == 4096 && !shader.WaveOps && !shader.DoubleOps);

    D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 memory;
    memset(&memory, 0xa5, sizeof(memory));
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, &memory,
        sizeof(memory)) == S_OK);
    CHECK(memory.IOCoherent && !memory.UMA && !memory.CacheCoherent);

    D3D12DDI_ROW_MAJOR_LAYOUT_CAPS layout;
    memset(&layout, 0, sizeof(layout));
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, &layout,
        sizeof(layout)) == S_OK && layout.SubCaps[0].MaxElementSize && !layout.Flags);
    for (unsigned i = 0; i < 2; ++i)
        CHECK(within(layout.SubCaps[i].BaseOffsetAlignment, 512) &&
              within(layout.SubCaps[i].PitchAlignment, 256) &&
              within(layout.SubCaps[i].DepthPitchAlignment, 256));

    D3D12DDI_GPUVA_CAPS_0004 address = {0};
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_GPUVA_CAPS, &address,
        sizeof(address)) == S_OK && address.MaxGPUVirtualAddressBitsPerResource == 40);
    UINT unknown[4] = {1, 2, 3, 4};
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES,
        unknown, sizeof(unknown)) == S_OK && !unknown[0] && !unknown[3]);
    CHECK(caps(funcs, adapter, D3D12DDICAPS_TYPE_SHADER, NULL, 4) == E_INVALIDARG);
    return 0;
}

static int check_device(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter)
{
    const D3D12DDIARG_CALCPRIVATEDEVICESIZE size_args = {0};
    CHECK(funcs->pfnCalcPrivateDeviceSize(adapter, &size_args));
    CHECK(funcs->pfnCalcPrivateDeviceSize(adapter, &size_args) <= 256);
    static union { UINT64 align; unsigned char bytes[256]; } storage;
    D3D12DDIARG_CREATEDEVICE_0003 create = {
        .Interface = (UINT)(D3D12DDI_SUPPORTED_0062 >> 32),
        .Version = 0x00020000, /* what D3D12Core 10.0.26100.9818 passes for 0062 */
        .hDrvDevice = {&storage},
    };
    CHECK(funcs->pfnCreateDevice(adapter, &create) == S_OK);
    create.Version += 0x10000;
    CHECK(funcs->pfnCreateDevice(adapter, &create) == E_INVALIDARG);
    UINT32 optional = 7;
    CHECK(funcs->pfnGetOptionalDDITables(adapter, &optional, NULL) == S_OK && !optional);

    static D3D12DDI_DEVICE_FUNCS_CORE_0062 core;
    const D3D12DDI_HRTTABLE rt = {0};
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_DEVICE_CORE, &core,
        sizeof(core) - sizeof(void *), 0, rt) == E_INVALIDARG);
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO, &core,
        sizeof(core), 0, rt) == E_NOTIMPL);
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_DEVICE_CORE, &core,
        sizeof(core), 0, rt) == S_OK && every_slot_set(&core, sizeof(core)));
    const D3D12DDI_HDEVICE device = {&storage};

    /* What the runtime needs while creating a device succeeds... */
    UINT64 root_storage = 0;
    const D3D12DDI_HROOTSIGNATURE root = {&root_storage};
    const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 root_args = {0};
    CHECK(core.pfnCreateRootSignature(device, &root_args, root) == S_OK && root_storage);
    core.pfnDestroyRootSignature(device, root);
    const D3D12DDI_ROOT_SIGNATURE_0013 bad_root = {.NumParameters = 1};
    D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 bad_args = {
        .Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1, .pRootSignature_1_1 = &bad_root,
    };
    CHECK(core.pfnCreateRootSignature(device, &bad_args, root) == E_INVALIDARG);
    bad_args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_2;
    CHECK(core.pfnCreateRootSignature(device, &bad_args, root) == E_NOTIMPL);
    D3D12DDI_ROOT_PARAMETER_0013 parameters[] = {
        {.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
         .Constants = {.Num32BitValues = 62}},
        {.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV},
    };
    const D3D12DDI_ROOT_SIGNATURE_0013 signature = {
        .NumParameters = ARRAYSIZE(parameters), .pRootParameters = parameters,
    };
    bad_args.Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1;
    bad_args.pRootSignature_1_1 = &signature;
    D3D12DDI_HROOTSIGNATURE combined = {
        calloc(1, core.pfnCalcPrivateRootSignatureSize(device, &bad_args)),
    };
    CHECK(combined.pDrvPrivate && core.pfnCreateRootSignature(device, &bad_args, combined) == S_OK);
    parameters[0].Constants.Num32BitValues++;
    CHECK(core.pfnCreateRootSignature(device, &bad_args, combined) == E_INVALIDARG);
    const struct osvgpu_d3d12_root *saved = combined.pDrvPrivate;
    CHECK(saved->desc.pRootParameters[0].Constants.Num32BitValues == 62);
    core.pfnDestroyRootSignature(device, combined);
    free(combined.pDrvPrivate);
    CHECK(core.pfnCreateCommandPool(device, NULL, (D3D12DDI_HCOMMANDPOOL_0040){0}) == S_OK);
    CHECK(core.pfnCreateFence(device, (D3D12DDI_HFENCE){0}, NULL) == S_OK);
    CHECK(core.pfnCalcPrivateShaderSize(device, NULL) == sizeof(struct osvgpu_d3d12_shader));
    CHECK(core.pfnCalcPrivateRootSignatureSize(device, NULL) == sizeof(void *));
    CHECK(core.pfnGetDescriptorSizeInBytes(device, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV) == 32);
    /* ...a queue or list asked for with no arguments is refused, as is what is
     * not made yet. */
    CHECK(core.pfnCreateCommandQueue(device, NULL, (D3D12DDI_HCOMMANDQUEUE){0},
        (D3D12DDI_HRTCOMMANDQUEUE){0}) == E_INVALIDARG);
    CHECK(core.pfnCreateCommandList(device, NULL, (D3D12DDI_HCOMMANDLIST){0},
        (D3D12DDI_HRTCOMMANDLIST){0}) == E_INVALIDARG);
    CHECK(core.pfnCreateDescriptorHeap(device, NULL, (D3D12DDI_HDESCRIPTORHEAP){0}) == E_INVALIDARG);
    CHECK(core.pfnCreateHeapAndResource(device, NULL, (D3D12DDI_HHEAP){0},
        (D3D12DDI_HRTRESOURCE){0}, NULL, NULL, (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){0},
        (D3D12DDI_HRESOURCE){0}) == E_INVALIDARG);
    CHECK(core.pfnMapHeap(device, (D3D12DDI_HHEAP){0}, NULL) == E_INVALIDARG);
    const D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes = core.pfnCalcPrivateHeapAndResourceSizes(
        device, NULL, NULL, (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){0});
    CHECK(!sizes.Heap && !sizes.Resource);

    UINT support = 123, levels = 123, nodes[2] = {7, 7};
    core.pfnCheckFormatSupport(device, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
    CHECK(support == (D3D12DDI_FORMAT_SUPPORT_RENDERTARGET | D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D12DDI_FORMAT_SUPPORT_BLENDABLE |
        D3D12DDI_FORMAT_SUPPORT_DISPLAY | D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER));
    core.pfnCheckMultisampleQualityLevels(device, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, &levels);
    CHECK(levels == 1);
    core.pfnCheckMultisampleQualityLevels(device, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 0, &levels);
    CHECK(!levels);
    core.pfnQueryNodeMap(device, 2, nodes);
    CHECK(nodes[0] == 0 && nodes[1] == 1);

    /* Fill sequence from the Windows D3D12Core trial with interface 0062. */
    static D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 list[2];
    D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue;
    D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 extended;
    CHECK(sizeof(core) == 920 && sizeof(list[0]) == 536 &&
          sizeof(queue) == 56 && sizeof(extended) == 32);
    CHECK(funcs->pfnFillDDITable(adapter, 0, &core, 920, 0, rt) == S_OK &&
          every_slot_set(&core, sizeof(core)));
    CHECK(funcs->pfnFillDDITable(adapter, 1, &list[0], 536, 0,
        (D3D12DDI_HRTTABLE){(HANDLE)0x398}) == S_OK && every_slot_set(&list[0], sizeof(list[0])));
    CHECK(funcs->pfnFillDDITable(adapter, 1, &list[1], 536, 1,
        (D3D12DDI_HRTTABLE){(HANDLE)0x5f0}) == S_OK && every_slot_set(&list[1], sizeof(list[1])));
    CHECK(funcs->pfnFillDDITable(adapter, 2, &queue, 56, 0, rt) == S_OK &&
          every_slot_set(&queue, sizeof(queue)));
    CHECK(funcs->pfnFillDDITable(adapter, 8, &extended, 32, 0, rt) == S_OK &&
          every_slot_set(&extended, sizeof(extended)));
    UINT32 features = 5;
    CHECK(extended.pfnGetSupportedExtendedFeatures(device, &features, NULL) == S_OK && !features);
    CHECK(extended.pfnSetExtendedFeatureCallbacks(device,
        D3D12DDI_TABLE_TYPE_DEVICE_CORE, NULL, 0) == E_NOTIMPL);

    D3D12DDI_EXTENDED_FEATURES_FUNCS_0020 legacy;
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES, &legacy,
        sizeof(legacy), 0, rt) == S_OK && every_slot_set(&legacy, sizeof(legacy)));
    DXGI1_6_1_DDI_BASE_FUNCTIONS dxgi;
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_DXGI, &dxgi,
        sizeof(dxgi), 0, rt) == S_OK && every_slot_set(&dxgi, sizeof(dxgi)));
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_DXGI, &dxgi,
        sizeof(dxgi) - sizeof(void *), 0, rt) == S_OK);
    funcs->pfnDestroyDevice(device);
    return 0;
}

#include "test_umd_d3d12_queue.inc"
#include "test_umd_d3d12_resource.inc"

static int check_query_fallback(void)
{
    D3D12DDI_DEVICE_FUNCS_CORE_0062 core;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 commands;
    osvgpu_d3d12_fill_core(&core);
    CHECK(osvgpu_d3d12_init_table((D3D12DDI_HADAPTER){0}, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
        &commands, sizeof(commands), (D3D12DDI_HRTTABLE){0}) == S_OK);
    reset_resource_mock(F_NONE);
    resource_core.pfnSetCommandListErrorCb = mock_set_list_error;

    struct osvgpu_d3d12_heap_backing backing = {
        .device = &resource_device, .address = 0x200000000ull, .bytes = 65536,
    };
    struct osvgpu_d3d12_resource resource = {
        .type = D3D12DDI_RT_BUFFER, .backing = &backing, .bytes = 30000,
    };
    const D3D12DDI_HRESOURCE destination = {&resource};
    struct osvgpu_d3d12_list list = {
        .magic = OSVGPU_D3D12_LIST_MAGIC, .device = &resource_device, .runtime = {MOCK_RT_LIST},
        .recording = TRUE,
    };
    const D3D12DDI_HCOMMANDLIST command = {&list};
    struct osvgpu_d3d12_query_heap storage;
    const D3D12DDI_HQUERYHEAP heap = {&storage};
    D3D12DDIARG_CREATE_QUERY_HEAP_0001 args = {
        .Type = D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS, .NodeMask = 1,
    };
    CHECK(core.pfnCalcPrivateQueryHeapSize(resource_handle, &args) == sizeof(storage));
    CHECK(core.pfnCreateQueryHeap(resource_handle, &args, heap) == E_INVALIDARG);
    args.Count = 256;
    args.Type = D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP;
    CHECK(core.pfnCreateQueryHeap(resource_handle, &args, heap) == E_NOTIMPL);

    const struct {
        D3D12DDI_QUERY_HEAP_TYPE heap_type;
        D3D12DDI_QUERY_TYPE type;
        UINT bytes;
    } cases[] = {
        {D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION, D3D12DDI_QUERY_TYPE_OCCLUSION, 8},
        {D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION, D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION, 8},
        {D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP, D3D12DDI_QUERY_TYPE_TIMESTAMP, 8},
        {D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS, D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS, 88},
        {D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS, D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3, 16},
    };
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        const D3D12DDI_QUERY_TYPE type = cases[i].type;
        args.Type = cases[i].heap_type;
        CHECK(core.pfnCreateQueryHeap(resource_handle, &args, heap) == S_OK);
        commands.pfnBeginQuery(command, heap, type, 255);
        if (type == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
            CHECK(list.recording_error == E_INVALIDARG);
            list.recording_error = S_OK;
        }
        commands.pfnEndQuery(command, heap, type, 255);
        CHECK(!list.count && list.recording_error == S_OK);

        resource_device.copy = 0;
        commands.pfnResolveQueryData(command, heap, type, 255, 1, destination, 8);
        CHECK(list.count == cases[i].bytes / 4 * OSVGPU_HOST_SEMA_DWORDS);
        for (UINT n = 0; n < cases[i].bytes / 4; ++n) {
            const UINT32 *word = list.words + n * OSVGPU_HOST_SEMA_DWORDS;
            CHECK(word[0] == OSVGPU_HOST_SEMA_HDR && word[1] == 2 &&
                  word[2] == 8 + 4 * n && word[3] == 0);
        }
        list.count = 0;
        if (type == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS) {
            resource_device.copy = OSVGPU_D3D12_COPY_BOUND;
            commands.pfnResolveQueryData(command, heap, type, 0, 256, destination, 8);
            const UINT32 *second = list.words + OSVGPU_TWOD_FILL_DWORDS;
            CHECK(list.count == 2 * OSVGPU_TWOD_FILL_DWORDS &&
                  list.words[12] == 0 && list.words[22] == 0 &&
                  list.words[27] == 2 && list.words[29] == 4096 &&
                  second[12] == 16384 && second[22] == 0 &&
                  second[27] == 0 && second[29] == (8 + 256 * 88 - 16384) / 4);
            list.count = 0;
        }
        commands.pfnResolveQueryData(command, heap, type, 255, 2, destination, 8);
        CHECK(list.recording_error == E_INVALIDARG && !list.count);
        list.recording_error = S_OK;
        commands.pfnResolveQueryData(command, heap, type, 255, 1, destination, resource.bytes);
        CHECK(list.recording_error == E_INVALIDARG && !list.count);
        list.recording_error = S_OK;
        core.pfnDestroyQueryHeap(resource_handle, heap);
        CHECK(!storage.device);
    }
    puts("D3D12 query heaps, ordered zero resolve packets and range checks passed");
    return 0;
}

static int check_r4_query_fallback(void)
{
    D3D12DDI_DEVICE_FUNCS_CORE_0062 dev;
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 cmd;
    osvgpu_d3d12_fill_core(&dev);
    CHECK(osvgpu_d3d12_init_table((D3D12DDI_HADAPTER){0},D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
        &cmd,sizeof(cmd),(D3D12DDI_HRTTABLE){0})==S_OK);
    reset_resource_mock(F_NONE);
    resource_core.pfnSetCommandListErrorCb=mock_set_list_error;
    struct osvgpu_d3d12_heap_backing backing={.device=&resource_device,.address=0x200000000ull,.bytes=65536};
    struct osvgpu_d3d12_resource resource={.type=D3D12DDI_RT_BUFFER,.backing=&backing,.bytes=30000};
    D3D12DDI_HRESOURCE dst={&resource};
    struct osvgpu_d3d12_list list={.magic=OSVGPU_D3D12_LIST_MAGIC,.device=&resource_device,.recording=TRUE};
    D3D12DDI_HCOMMANDLIST command={&list};
    const D3D12DDI_QUERY_TYPE types[]={D3D12DDI_QUERY_TYPE_OCCLUSION,D3D12DDI_QUERY_TYPE_TIMESTAMP,
        D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION};
    for (UINT i=0;i<ARRAYSIZE(types);++i) {
        D3D12DDIARG_CREATE_QUERY_HEAP_0001 args={i==3?D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION:(D3D12DDI_QUERY_HEAP_TYPE)i,256,1};
        D3D12DDI_HQUERYHEAP heap={calloc(1,dev.pfnCalcPrivateQueryHeapSize(resource_handle,&args))};
        CHECK(heap.pDrvPrivate && dev.pfnCreateQueryHeap(resource_handle,&args,heap)==S_OK);
        if(i!=1) cmd.pfnBeginQuery(command,heap,types[i],255);
        cmd.pfnEndQuery(command,heap,types[i],255);
        CHECK(!list.count && list.recording_error==S_OK);
        UINT bytes=i==2?88:8;
        resource_device.copy=OSVGPU_D3D12_COPY_BOUND;
        cmd.pfnResolveQueryData(command,heap,types[i],255,1,dst,8);
        CHECK(list.count==OSVGPU_TWOD_FILL_DWORDS && list.words[11]==2 && !list.words[12] &&
            !list.words[22] && list.words[27]==2 && list.words[29]==2+bytes/4);
        list.count=0;
        if(i==2) {
            cmd.pfnResolveQueryData(command,heap,types[i],0,256,dst,8);
            CHECK(list.count==2*OSVGPU_TWOD_FILL_DWORDS && list.words[29]==4096 &&
                list.words[OSVGPU_TWOD_FILL_DWORDS+12]==16384 &&
                list.words[OSVGPU_TWOD_FILL_DWORDS+29]==(8+256*88-16384)/4);
            list.count=0;
        }
        resource_device.copy=0;
        cmd.pfnResolveQueryData(command,heap,types[i],255,1,dst,8);
        CHECK(list.count==bytes/4*OSVGPU_HOST_SEMA_DWORDS);
        for (UINT n=0;n<bytes/4;++n) {
            const UINT *w=list.words+n*OSVGPU_HOST_SEMA_DWORDS;
            CHECK(w[0]==OSVGPU_HOST_SEMA_HDR && w[1]==2 && w[2]==8+4*n && !w[3]);
        }
        list.count=0;
        cmd.pfnResolveQueryData(command,heap,types[i],255,2,dst,8);
        CHECK(list.recording_error==E_INVALIDARG && !list.count);
        list.recording_error=S_OK;
        cmd.pfnResolveQueryData(command,heap,types[i],255,1,dst,resource.bytes);
        CHECK(list.recording_error==E_INVALIDARG && !list.count);
        list.recording_error=S_OK;
        dev.pfnDestroyQueryHeap(resource_handle,heap);
        free(heap.pDrvPrivate);
    }
    puts("RESULT query heap creation, ordered zero ranges and guards PASS");
    return 0;
}

int main(int argc, char **argv)
{
    if (check_query_fallback()) return 1;
    if (argc==2 && !strcmp(argv[1],"--queries")) return 0;
    D3DDDI_ADAPTERCALLBACKS callbacks = {0};
    D3D12DDI_ADAPTERFUNCS funcs;
    D3D12DDIARG_OPENADAPTER args = {
        .hRTAdapter = {(HANDLE)1},
        .pAdapterCallbacks = &callbacks,
        .pAdapterFuncs = &funcs,
    };
    CHECK(OpenAdapter12(&args) == S_OK);
    CHECK(every_slot_set(&funcs, sizeof(funcs)));

    UINT32 entries = 0;
    UINT64 versions[2] = {1, 2};
    CHECK(funcs.pfnGetSupportedVersions(args.hAdapter, &entries, NULL) == S_OK && entries == 1);
    entries = 0;
    CHECK(funcs.pfnGetSupportedVersions(args.hAdapter, &entries, versions) == E_INVALIDARG &&
          versions[0] == 1);
    entries = 2;
    CHECK(funcs.pfnGetSupportedVersions(args.hAdapter, &entries, versions) == S_OK &&
          entries == 1 && versions[0] == D3D12DDI_SUPPORTED_0062 && versions[1] == 2);

    if (check_caps(&funcs, args.hAdapter) || check_device(&funcs, args.hAdapter) ||
        check_shared_bgra() || check_imgui_heaps_and_constants() || check_committed_buffers() || check_swap_resources() || check_resources() || check_r4_query_fallback() || check_empty_list_dispatch(&funcs, args.hAdapter) ||
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
        check_compute_state(&funcs, args.hAdapter) ||
#endif
        check_queue_creation(&funcs, args.hAdapter) ||
        check_submission(&funcs, args.hAdapter) ||
        check_submissions_ahead(&funcs, args.hAdapter) ||
        check_slow_gpu(&funcs, args.hAdapter) ||
        check_device_removed(&funcs, args.hAdapter) || check_lists(&funcs, args.hAdapter) ||
        check_copies(&funcs, args.hAdapter) || check_guest_callbacks(&funcs, args.hAdapter))
        return 1;
    CHECK(funcs.pfnCloseAdapter(args.hAdapter) == S_OK);
    puts("D3D12 switched-on adapter, caps and device tables passed");
    puts("D3D12 queues, command lists, submission and device removal passed");
    puts("D3D12 CopyBufferRegion on a direct list (card #264): the copy object asked "
         "for once per device, exact bytes in pieces before the release, refusals "
         "that fail only the list passed");
    puts("D3D12 queues with the guest runtime's callbacks (card #29): the paging queue "
         "through the kernel callbacks, compute queues and distinct refusals passed");
    return 0;
}
