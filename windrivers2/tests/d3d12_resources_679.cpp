// SPDX-License-Identifier: MIT
#include <windows.h>
#include <dxgi1_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <vector>

using Microsoft::WRL::ComPtr;

struct Failure {};
enum class Outcome { pass, unsupported };
static const char *case_name;

static HRESULT step(const char *name, HRESULT status)
{
    printf("STEP case=%s op=%s hr=0x%08lx\n", case_name, name, static_cast<unsigned long>(status));
    return status;
}

static void check(const char *name, HRESULT status)
{
    if (FAILED(step(name, status)))
        throw Failure{};
}

static void oracle(const char *name, bool match)
{
    check(name, match ? S_OK : E_FAIL);
}

static D3D12_HEAP_PROPERTIES properties(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    return heap;
}

static D3D12_RESOURCE_DESC buffer_desc(UINT64 bytes)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}

static D3D12_RESOURCE_DESC texture_desc(DXGI_FORMAT format, UINT samples = 1,
    D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = desc.Height = 16;
    desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = samples;
    desc.Flags = flags;
    return desc;
}

struct Probe {
    ComPtr<IDXGIAdapter3> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr;
    UINT64 value = 0;

    Probe()
    {
        ComPtr<IDXGIFactory4> factory;
        check("CreateDXGIFactory1", CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        ComPtr<IDXGIAdapter1> candidate;
        for (UINT i = 0; factory->EnumAdapters1(i, candidate.ReleaseAndGetAddressOf()) == S_OK; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            check("GetDesc1", candidate->GetDesc1(&desc));
            if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                std::wcsstr(desc.Description, L"Open Source vGPU")) {
                check("QueryInterface-Adapter3", candidate.As(&adapter));
                break;
            }
        }
        check("FindProjectAdapter", adapter ? S_OK : DXGI_ERROR_NOT_FOUND);
        check("D3D12CreateDevice", D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
            IID_PPV_ARGS(&device)));
        D3D12_COMMAND_QUEUE_DESC desc{};
        check("CreateCommandQueue", device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
        check("CreateFence", device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        check("CreateEvent", event ? S_OK : HRESULT_FROM_WIN32(GetLastError()));
    }

    ~Probe() { if (event) CloseHandle(event); }

    ComPtr<ID3D12Resource> resource(const char *op, D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC &desc,
        D3D12_RESOURCE_STATES state)
    {
        auto props = properties(type);
        ComPtr<ID3D12Resource> result;
        check(op, device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
            IID_PPV_ARGS(&result)));
        return result;
    }

    ComPtr<ID3D12Resource> buffer(const char *op, D3D12_HEAP_TYPE type, UINT64 bytes)
    {
        const auto state = type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ :
            D3D12_RESOURCE_STATE_COPY_DEST;
        return resource(op, type, buffer_desc(bytes), state);
    }

    void submit(ID3D12GraphicsCommandList *list)
    {
        check("Close-command-list", list->Close());
        ID3D12CommandList *lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        check("ExecuteCommandLists-device-status", device->GetDeviceRemovedReason());
        check("Signal", queue->Signal(fence.Get(), ++value));
        check("SetEventOnCompletion", fence->SetEventOnCompletion(value, event));
        const DWORD wait = WaitForSingleObject(event, 5000);
        check("WaitForSingleObject", wait == WAIT_OBJECT_0 ? S_OK :
            HRESULT_FROM_WIN32(wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError()));
        check("Fence-device-status", device->GetDeviceRemovedReason());
        oracle("Fence-completed-value", fence->GetCompletedValue() >= value &&
            fence->GetCompletedValue() != UINT64_MAX);
    }
};

struct Recording {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    explicit Recording(Probe &probe, ID3D12PipelineState *pipeline = nullptr)
    {
        check("CreateCommandAllocator", probe.device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
        check("CreateCommandList", probe.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            allocator.Get(), pipeline, IID_PPV_ARGS(&list)));
    }
};

static void transition(ID3D12GraphicsCommandList *list, ID3D12Resource *resource,
    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}

static void write_upload(ID3D12Resource *resource, const std::vector<uint8_t> &data)
{
    void *mapped = nullptr;
    const D3D12_RANGE no_read{};
    check("Map-upload", resource->Map(0, &no_read, &mapped));
    memcpy(mapped, data.data(), data.size());
    const D3D12_RANGE written{0, data.size()};
    resource->Unmap(0, &written);
}

static std::vector<uint8_t> readback(ID3D12Resource *resource, size_t size)
{
    void *mapped = nullptr;
    const D3D12_RANGE range{0, size}, no_write{};
    check("Map-readback", resource->Map(0, &range, &mapped));
    const auto *bytes = static_cast<const uint8_t *>(mapped);
    std::vector<uint8_t> data(bytes, bytes + size);
    resource->Unmap(0, &no_write);
    return data;
}

static uint8_t pattern(size_t index)
{
    return static_cast<uint8_t>((index * 29u) ^ (index >> 3u));
}

static Outcome copy_buffer(Probe &probe)
{
    std::vector<uint8_t> input(4096, 0x5c), expected(2048, 0x5c);
    for (UINT i = 0; i < 1024; ++i)
        input[i] = expected[128 + i] = pattern(i);
    auto upload = probe.buffer("CreateCommittedResource-upload", D3D12_HEAP_TYPE_UPLOAD, input.size());
    auto target = probe.buffer("CreateCommittedResource-default", D3D12_HEAP_TYPE_DEFAULT, expected.size());
    auto output = probe.buffer("CreateCommittedResource-readback", D3D12_HEAP_TYPE_READBACK, expected.size());
    write_upload(upload.Get(), input);
    Recording commands(probe);
    commands.list->CopyBufferRegion(target.Get(), 0, upload.Get(), 2048, expected.size());
    transition(commands.list.Get(), target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(commands.list.Get(), target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    commands.list->CopyBufferRegion(target.Get(), 128, upload.Get(), 0, 1024);
    transition(commands.list.Get(), target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands.list->CopyBufferRegion(output.Get(), 0, target.Get(), 0, expected.size());
    check("CopyBufferRegion-device-status", probe.device->GetDeviceRemovedReason());
    probe.submit(commands.list.Get());
    oracle("CopyBufferRegion-byte-oracle", readback(output.Get(), expected.size()) == expected);
    return Outcome::pass;
}

static D3D12_TEXTURE_COPY_LOCATION subresource(ID3D12Resource *resource)
{
    D3D12_TEXTURE_COPY_LOCATION location{};
    location.pResource = resource;
    location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    return location;
}

static D3D12_TEXTURE_COPY_LOCATION footprint(ID3D12Resource *resource,
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &layout)
{
    D3D12_TEXTURE_COPY_LOCATION location{};
    location.pResource = resource;
    location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    location.PlacedFootprint = layout;
    return location;
}

static Outcome copy_texture(Probe &probe, DXGI_FORMAT format, bool boxed)
{
    const auto desc = texture_desc(format);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    probe.device->GetCopyableFootprints(&desc, 0, 1, 512, &layout, &rows, &row_bytes, &total);
    oracle("GetCopyableFootprints", total != UINT64_MAX && rows && row_bytes &&
        row_bytes <= layout.Footprint.RowPitch && rows <= 16 && layout.Offset == 512);
    const size_t size = layout.Offset + static_cast<size_t>(layout.Footprint.RowPitch) * rows;
    const UINT64 seed_offset = (size + 511u) & ~UINT64{511};
    auto upload = probe.buffer("CreateCommittedResource-texture-upload", D3D12_HEAP_TYPE_UPLOAD,
        seed_offset + size);
    auto output = probe.buffer("CreateCommittedResource-texture-readback", D3D12_HEAP_TYPE_READBACK, size);
    auto src = probe.resource("CreateCommittedResource-source-texture", D3D12_HEAP_TYPE_DEFAULT,
        desc, D3D12_RESOURCE_STATE_COPY_DEST);
    auto dst = probe.resource("CreateCommittedResource-destination-texture", D3D12_HEAP_TYPE_DEFAULT,
        desc, D3D12_RESOURCE_STATE_COPY_DEST);
    std::vector<uint8_t> input(seed_offset + size, 0xa5), expected(size, 0xa5);
    for (UINT y = 0; y < rows; ++y)
        for (UINT x = 0; x < row_bytes; ++x)
            input[layout.Offset + y * layout.Footprint.RowPitch + x] = pattern(y * row_bytes + x);
    write_upload(upload.Get(), input);

    const auto upload_location = footprint(upload.Get(), layout);
    const auto src_location = subresource(src.Get());
    const auto dst_location = subresource(dst.Get());
    const auto output_location = footprint(output.Get(), layout);
    Recording commands(probe);
    commands.list->CopyBufferRegion(output.Get(), 0, upload.Get(), seed_offset, size);
    commands.list->CopyTextureRegion(&src_location, 0, 0, 0, &upload_location, nullptr);
    check("CopyTextureRegion-upload-device-status", probe.device->GetDeviceRemovedReason());
    transition(commands.list.Get(), src.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_BOX box{4, 4, 0, 12, 12, 1};
    if (boxed) {
        auto seed_layout = layout;
        seed_layout.Offset = seed_offset;
        const auto seed = footprint(upload.Get(), seed_layout);
        commands.list->CopyTextureRegion(&dst_location, 0, 0, 0, &seed, nullptr);
        transition(commands.list.Get(), dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(commands.list.Get(), dst.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    commands.list->CopyTextureRegion(&dst_location, boxed ? 2 : 0, boxed ? 3 : 0, 0,
        &src_location, boxed ? &box : nullptr);
    check("CopyTextureRegion-texture-to-texture-device-status", probe.device->GetDeviceRemovedReason());
    transition(commands.list.Get(), dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands.list->CopyTextureRegion(&output_location, 0, 0, 0, &dst_location, nullptr);
    check("CopyTextureRegion-readback-device-status", probe.device->GetDeviceRemovedReason());
    probe.submit(commands.list.Get());

    for (UINT y = 0; y < rows; ++y)
        for (UINT x = 0; x < row_bytes; ++x) {
            const size_t at = layout.Offset + y * layout.Footprint.RowPitch + x;
            if (!boxed)
                expected[at] = input[at];
            else if (x >= 8 && x < 40 && y >= 3 && y < 11)
                expected[at] = input[layout.Offset + (y + 1) * layout.Footprint.RowPitch + x + 8];
        }
    oracle("CopyTextureRegion-byte-and-padding-oracle", readback(output.Get(), size) == expected);
    return Outcome::pass;
}

static UINT64 usage(Probe &probe, const char *op)
{
    UINT64 combined = 0;
    const DXGI_MEMORY_SEGMENT_GROUP segments[] = {
        DXGI_MEMORY_SEGMENT_GROUP_LOCAL, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL,
    };
    for (const auto segment : segments) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        const HRESULT result = probe.adapter->QueryVideoMemoryInfo(0, segment, &info);
        printf("STEP case=%s op=%s hr=0x%08lx segment=%u usage=%llu budget=%llu reservation=%llu\n",
            case_name, op, static_cast<unsigned long>(result), static_cast<unsigned>(segment),
            static_cast<unsigned long long>(info.CurrentUsage), static_cast<unsigned long long>(info.Budget),
            static_cast<unsigned long long>(info.CurrentReservation));
        if (FAILED(result))
            throw Failure{};
        combined += info.CurrentUsage;
    }
    return combined;
}

static Outcome placed_and_accounting(Probe &probe)
{
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    check("CheckFeatureSupport-options", probe.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS,
        &options, sizeof(options)));
    oracle("ResourceHeapTier-valid", options.ResourceHeapTier == D3D12_RESOURCE_HEAP_TIER_1 ||
        options.ResourceHeapTier == D3D12_RESOURCE_HEAP_TIER_2);

    constexpr UINT64 allocation_bytes = 8 * 1024 * 1024;
    constexpr UINT64 placed_offset = 65536;
    constexpr UINT region = 256;
    std::vector<uint8_t> input(3 * region);
    for (UINT i = 0; i < input.size(); ++i)
        input[i] = pattern(i);
    auto upload = probe.buffer("CreateCommittedResource-accounting-upload", D3D12_HEAP_TYPE_UPLOAD, input.size());
    auto output = probe.buffer("CreateCommittedResource-accounting-readback", D3D12_HEAP_TYPE_READBACK, input.size());
    write_upload(upload.Get(), input);

    D3D12_HEAP_DESC heap_desc{};
    heap_desc.SizeInBytes = allocation_bytes;
    heap_desc.Properties = properties(D3D12_HEAP_TYPE_DEFAULT);
    if (options.ResourceHeapTier == D3D12_RESOURCE_HEAP_TIER_1) {
        ComPtr<ID3D12Heap> unsupported_heap;
        const HRESULT result = step("CreateHeap-tier1-mixed", probe.device->CreateHeap(&heap_desc,
            IID_PPV_ARGS(&unsupported_heap)));
        oracle("tier1-mixed-rejected", result == E_INVALIDARG && !unsupported_heap);
    }
    heap_desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
    const auto before = usage(probe, "QueryVideoMemoryInfo-baseline");
    auto committed = probe.buffer("CreateCommittedResource-accounted", D3D12_HEAP_TYPE_DEFAULT, allocation_bytes);
    const auto after_committed = usage(probe, "QueryVideoMemoryInfo-committed");
    ComPtr<ID3D12Heap> heap;
    check("CreateHeap-buffer-only", probe.device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    const auto after_heap = usage(probe, "QueryVideoMemoryInfo-explicit-heap");
    ComPtr<ID3D12Resource> a, b;
    const auto desc = buffer_desc(allocation_bytes - placed_offset);
    check("CreatePlacedResource-A", probe.device->CreatePlacedResource(heap.Get(), placed_offset, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&a)));
    check("CreatePlacedResource-B", probe.device->CreatePlacedResource(heap.Get(), placed_offset, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&b)));
    const auto after_views = usage(probe, "QueryVideoMemoryInfo-placed-views");
    oracle("alias-GPUVA-shared", a->GetGPUVirtualAddress() && a->GetGPUVirtualAddress() == b->GetGPUVirtualAddress());

    Recording commands(probe);
    ID3D12Resource *resources[] = {committed.Get(), a.Get(), b.Get()};
    for (UINT i = 0; i < 3; ++i) {
        if (i) {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
            barrier.Aliasing = {i == 1 ? b.Get() : a.Get(), resources[i]};
            commands.list->ResourceBarrier(1, &barrier);
            check("Aliasing-barrier-device-status", probe.device->GetDeviceRemovedReason());
        }
        commands.list->CopyBufferRegion(resources[i], 0, upload.Get(), i * region, region);
        transition(commands.list.Get(), resources[i], D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        commands.list->CopyBufferRegion(output.Get(), i * region, resources[i], 0, region);
    }
    probe.submit(commands.list.Get());
    oracle("committed-placed-alias-readback", readback(output.Get(), input.size()) == input);
    b.Reset();
    a.Reset();
    heap.Reset();
    committed.Reset();
    usage(probe, "QueryVideoMemoryInfo-after-release");

    // DXGI reports process usage. Allow background changes and compare both segments.
    oracle("committed-charged", after_committed >= before + allocation_bytes / 2);
    oracle("explicit-heap-charged", after_heap >= after_committed + allocation_bytes / 2);
    oracle("placed-views-no-second-charge", after_views <= after_heap + allocation_bytes / 2);
    return Outcome::pass;
}

static Outcome reserved(Probe &probe)
{
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    check("CheckFeatureSupport-tiled-tier", probe.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS,
        &options, sizeof(options)));
    oracle("TiledResourcesTier-NOT_SUPPORTED", options.TiledResourcesTier == D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED);
    auto texture = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM);
    texture.Layout = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE;
    const auto buffer = buffer_desc(65536);
    for (const auto *desc : {&buffer, static_cast<const D3D12_RESOURCE_DESC *>(&texture)}) {
        ComPtr<ID3D12Resource> resource;
        const HRESULT result = step(desc == &buffer ? "CreateReservedResource-buffer" : "CreateReservedResource-texture",
            probe.device->CreateReservedResource(desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&resource)));
        oracle("reserved-refused-cleanly", FAILED(result) && result != E_OUTOFMEMORY &&
            result != DXGI_ERROR_DEVICE_REMOVED && !resource);
    }
    return copy_buffer(probe);
}

static ComPtr<ID3DBlob> compile_shader(const char *shader, const char *entry, const char *target)
{
    ComPtr<ID3DBlob> code, diagnostics;
    const HRESULT status = D3DCompile(shader, strlen(shader), "resources-679", nullptr, nullptr,
        entry, target, 0, 0, &code, &diagnostics);
    if (FAILED(status) && diagnostics)
        printf("SHADER_DIAGNOSTIC %s\n", static_cast<const char *>(diagnostics->GetBufferPointer()));
    check(entry, status);
    return code;
}

static Outcome msaa4(Probe &probe)
{
    const DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS quality{};
    quality.Format = format;
    quality.SampleCount = 4;
    check("CheckFeatureSupport-MSAA4", probe.device->CheckFeatureSupport(
        D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &quality, sizeof(quality)));
    const auto source_desc = texture_desc(format, 4, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    if (!quality.NumQualityLevels) {
        const auto props = properties(D3D12_HEAP_TYPE_DEFAULT);
        ComPtr<ID3D12Resource> resource;
        const HRESULT result = step("CreateCommittedResource-MSAA4-unadvertised",
            probe.device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &source_desc,
                D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&resource)));
        oracle("MSAA4-refused-cleanly", FAILED(result) && result != E_OUTOFMEMORY && !resource);
        copy_buffer(probe);
        return Outcome::unsupported;
    }

    auto source = probe.resource("CreateCommittedResource-MSAA4", D3D12_HEAP_TYPE_DEFAULT,
        source_desc, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto resolved_desc = texture_desc(format);
    auto resolved = probe.resource("CreateCommittedResource-resolve-destination", D3D12_HEAP_TYPE_DEFAULT,
        resolved_desc, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    probe.device->GetCopyableFootprints(&resolved_desc, 0, 1, 0, &layout, &rows, &row_bytes, &total);
    oracle("GetCopyableFootprints-MSAA4", row_bytes == 64 && rows == 16 &&
        total != UINT64_MAX && layout.Footprint.RowPitch >= row_bytes);
    auto output = probe.buffer("CreateCommittedResource-resolve-readback", D3D12_HEAP_TYPE_READBACK, total);

    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    ComPtr<ID3DBlob> serialized, signature_error;
    check("D3D12SerializeRootSignature", D3D12SerializeRootSignature(&root_desc,
        D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &signature_error));
    ComPtr<ID3D12RootSignature> root;
    check("CreateRootSignature", probe.device->CreateRootSignature(0, serialized->GetBufferPointer(),
        serialized->GetBufferSize(), IID_PPV_ARGS(&root)));
    static const char shader[] = R"(
float4 VS(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0);
}
float4 PS(uint sample_index : SV_SampleIndex) : SV_Target
{
    return (sample_index & 1) != 0 ? float4(1, 0, 0, 1) : float4(0, 0, 1, 1);
}
)";
    const auto vs = compile_shader(shader, "VS", "vs_5_0");
    const auto ps = compile_shader(shader, "PS", "ps_5_0");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root.Get();
    pso.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pso.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.RasterizerState.MultisampleEnable = TRUE;
    pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    auto &blend = pso.BlendState.RenderTarget[0];
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = format;
    pso.SampleDesc.Count = 4;
    ComPtr<ID3D12PipelineState> pipeline;
    check("CreateGraphicsPipelineState-MSAA4", probe.device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ComPtr<ID3D12DescriptorHeap> rtv;
    check("CreateDescriptorHeap-RTV", probe.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv)));
    const auto handle = rtv->GetCPUDescriptorHandleForHeapStart();
    probe.device->CreateRenderTargetView(source.Get(), nullptr, handle);
    Recording commands(probe, pipeline.Get());
    const D3D12_VIEWPORT viewport{0, 0, 16, 16, 0, 1};
    const D3D12_RECT scissor{0, 0, 16, 16};
    commands.list->SetGraphicsRootSignature(root.Get());
    commands.list->OMSetRenderTargets(1, &handle, TRUE, nullptr);
    commands.list->RSSetViewports(1, &viewport);
    commands.list->RSSetScissorRects(1, &scissor);
    commands.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands.list->DrawInstanced(3, 1, 0, 0);
    transition(commands.list.Get(), source.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
        D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    commands.list->ResolveSubresource(resolved.Get(), 0, source.Get(), 0, format);
    check("ResolveSubresource-device-status", probe.device->GetDeviceRemovedReason());
    transition(commands.list.Get(), resolved.Get(), D3D12_RESOURCE_STATE_RESOLVE_DEST,
        D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto src = subresource(resolved.Get());
    const auto dst = footprint(output.Get(), layout);
    commands.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    probe.submit(commands.list.Get());
    const auto pixels = readback(output.Get(), total);
    bool match = true;
    for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < 16; ++x) {
            const uint8_t *pixel = pixels.data() + y * layout.Footprint.RowPitch + x * 4;
            match &= pixel[0] >= 127 && pixel[0] <= 128 && !pixel[1] &&
                pixel[2] >= 127 && pixel[2] <= 128 && pixel[3] == 255;
        }
    oracle("ResolveSubresource-mixed-sample-pixel-oracle", match);
    return Outcome::pass;
}

static Outcome rgba_box(Probe &p) { return copy_texture(p, DXGI_FORMAT_R8G8B8A8_UNORM, true); }
static Outcome bgra(Probe &p) { return copy_texture(p, DXGI_FORMAT_B8G8R8A8_UNORM, false); }
static Outcome r8(Probe &p) { return copy_texture(p, DXGI_FORMAT_R8_UNORM, false); }
static Outcome fp16(Probe &p) { return copy_texture(p, DXGI_FORMAT_R16G16B16A16_FLOAT, false); }
static Outcome bc1(Probe &p) { return copy_texture(p, DXGI_FORMAT_BC1_UNORM, false); }
static Outcome bc3(Probe &p) { return copy_texture(p, DXGI_FORMAT_BC3_UNORM, false); }
static Outcome bc7(Probe &p) { return copy_texture(p, DXGI_FORMAT_BC7_UNORM, false); }

int main(int argc, char **argv)
{
    const char *filter = argc == 2 ? argv[1] : nullptr;
    if (argc > 2) {
        puts("usage: d3d12_resources_679 [case-name]");
        return 2;
    }
    const struct { const char *name; Outcome (*run)(Probe &); } cases[] = {
        {"placed-accounting-alias", placed_and_accounting}, {"buffer-copy", copy_buffer},
        {"rgba-box", rgba_box}, {"bgra", bgra}, {"r8", r8}, {"rgba16f", fp16},
        {"bc1", bc1}, {"bc3", bc3}, {"bc7", bc7},
        {"reserved-tier", reserved}, {"msaa4-resolve", msaa4},
    };
    unsigned pass = 0, fail = 0, unsupported = 0;
    for (const auto &test : cases) {
        if (filter && strcmp(filter, test.name))
            continue;
        case_name = test.name;
        try {
            Probe probe;
            const auto outcome = test.run(probe);
            if (outcome == Outcome::pass) {
                ++pass;
                printf("CASE %s PASS\n", test.name);
            } else {
                ++unsupported;
                printf("CASE %s UNSUPPORTED\n", test.name);
            }
        } catch (const Failure &) {
            ++fail;
            printf("CASE %s FAIL\n", test.name);
        }
    }
    if (!pass && !fail && !unsupported) {
        fprintf(stderr, "Unknown case %s\n", filter ? filter : "");
        return 2;
    }
    printf("RESULT resources679 pass=%u fail=%u unsupported=%u\n", pass, fail, unsupported);
    return fail ? 1 : 0;
}
