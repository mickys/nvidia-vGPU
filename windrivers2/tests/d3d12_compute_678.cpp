// SPDX-License-Identifier: MIT
#include "native_harness/d3d.h"
#include <cstdio>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#include <d3dcompiler.h>
#include <cstring>

struct compute_case {
    const char *name;
    bool shader, static_store, indirect, uav_barrier, separate_compute_queue;
    UINT expected[4];
};

static constexpr compute_case cases[] = {
    {"queue-copy", false, false, false, false, true, {2,4,6,8}},
    {"dispatch-uav-store", true, true, false, false, false, {0,0,0,19}},
    {"dispatch-root-views", true, false, false, false, false, {11,17,23,29}},
    {"execute-indirect", true, true, true, false, false, {0,0,0,19}},
    {"uav-barrier", true, true, false, true, false, {0,0,0,23}},
    {"direct-compute-copy", true, true, false, false, true, {0,0,0,19}},
};

static HRESULT step(const char *test, const char *name, HRESULT hr)
{
    std::printf("STEP case=%s op=%s hr=0x%08lx\n", test, name, static_cast<unsigned long>(hr));
    return hr;
}

static HRESULT compile(bool bounded, bool second, ID3DBlob **out)
{
    static constexpr char shader[] =
        "ByteAddressBuffer src : register(t0);"
        "RWByteAddressBuffer dst : register(u0);"
        "cbuffer params : register(b0) { uint scale; uint bias; };"
        "[numthreads(1,1,1)] void main(uint3 id : SV_DispatchThreadID) {"
        "uint offset=4*id.x; dst.Store(offset,src.Load(offset)*scale+bias); }";
    static constexpr char store[] =
        "RWByteAddressBuffer dst : register(u0);"
        "[numthreads(1,1,1)] void main() { dst.Store(12,STORE_VALUE); }";
    const D3D_SHADER_MACRO value[] = {{"STORE_VALUE", second ? "23" : "19"}, {nullptr,nullptr}};
    const char *source = bounded ? store : shader;
    ComPtr<ID3DBlob> diagnostics;
    HRESULT hr = D3DCompile(source, std::strlen(source), "compute_678", bounded ? value : nullptr, nullptr,
        "main", "cs_5_0", 0, 0, out, &diagnostics);
    if (FAILED(hr) && diagnostics)
        std::fputs(static_cast<const char *>(diagnostics->GetBufferPointer()), stderr);
    return hr;
}

static HRESULT make_buffer(ID3D12Device *dev, D3D12_HEAP_TYPE type, UINT bytes,
    D3D12_RESOURCE_FLAGS flags, ID3D12Resource **out)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1,
        DXGI_FORMAT_UNKNOWN, {1,0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
    const D3D12_RESOURCE_STATES state = type == D3D12_HEAP_TYPE_UPLOAD ?
        D3D12_RESOURCE_STATE_GENERIC_READ : type == D3D12_HEAP_TYPE_READBACK ?
        D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON;
    return dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        state, nullptr, IID_PPV_ARGS(out));
}

static HRESULT make_queue(ID3D12Device *dev, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandQueue **out)
{
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = type;
    return dev->CreateCommandQueue(&desc, IID_PPV_ARGS(out));
}

static void transition(ID3D12GraphicsCommandList *list, ID3D12Resource *resource,
    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}

static HRESULT run_case(ID3D12Device *dev, const compute_case &test)
{
    const char *name = test.name;
#define STEP(label, expr) do { HRESULT status = step(name, label, (expr)); \
    if (FAILED(status)) return status; } while (0)
#define RECORD(label, expr) do { expr; STEP(label, dev->GetDeviceRemovedReason()); } while (0)

    static constexpr UINT source[4] = {2,4,6,8};
    static constexpr UINT constants[2] = {3,5};
    static constexpr UINT zero[4] = {};
    static constexpr D3D12_DISPATCH_ARGUMENTS args = {1,1,1};
    constexpr UINT upload_bytes = 1024, copy_bytes = sizeof(source);
    constexpr UINT src_offset = 16, constants_offset = 256, args_offset = 772;
    ComPtr<ID3D12Resource> upload, staging, output, intermediate;
    ComPtr<ID3D12CommandQueue> direct, compute, copy;
    ComPtr<ID3D12CommandAllocator> prep_alloc, work_alloc, read_alloc;
    ComPtr<ID3D12GraphicsCommandList> prep, work, read;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline, second_pipeline;
    ComPtr<ID3D12CommandSignature> indirect;
    ComPtr<ID3D12Fence> fence;
    const auto work_type = test.separate_compute_queue ? D3D12_COMMAND_LIST_TYPE_COMPUTE :
        D3D12_COMMAND_LIST_TYPE_DIRECT;

    STEP("CreateCommandQueue.direct", make_queue(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &direct));
    if (test.separate_compute_queue)
        STEP("CreateCommandQueue.compute", make_queue(dev, work_type, &compute));
    else
        compute = direct;
    STEP("CreateCommandQueue.copy", make_queue(dev, D3D12_COMMAND_LIST_TYPE_COPY, &copy));
    STEP("CreateFence", dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    STEP("CreateCommittedResource.upload", make_buffer(dev, D3D12_HEAP_TYPE_UPLOAD, upload_bytes,
        D3D12_RESOURCE_FLAG_NONE, &upload));
    STEP("CreateCommittedResource.readback", make_buffer(dev, D3D12_HEAP_TYPE_READBACK, copy_bytes,
        D3D12_RESOURCE_FLAG_NONE, &staging));
    STEP("CreateCommittedResource.output", make_buffer(dev, D3D12_HEAP_TYPE_DEFAULT, copy_bytes,
        test.shader ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE, &output));
    STEP("CreateCommittedResource.input", make_buffer(dev, D3D12_HEAP_TYPE_DEFAULT,
            copy_bytes, D3D12_RESOURCE_FLAG_NONE, &intermediate));
    void *mapped = nullptr;
    D3D12_RANGE no_reads = {0,0};
    STEP("Map.upload", upload->Map(0, &no_reads, &mapped));
    BYTE *data = static_cast<BYTE *>(mapped);
    std::memcpy(data, zero, sizeof(zero));
    std::memcpy(data + src_offset, source, copy_bytes);
    std::memcpy(data + constants_offset, constants, sizeof(constants));
    std::memcpy(data + args_offset, &args, sizeof(args));
    D3D12_RANGE written = {0, args_offset + sizeof(args)};
    RECORD("Unmap.upload", upload->Unmap(0, &written));

    if (test.shader) {
        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = test.static_store ? 1 : 3;
        desc.pParameters = params;
        ComPtr<ID3DBlob> serialized, shader;
        STEP("D3D12SerializeRootSignature", D3D12SerializeRootSignature(&desc,
            D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr));
        STEP("CreateRootSignature.UAV-SRV-CBV", dev->CreateRootSignature(0,
            serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)));
        STEP("D3DCompile.cs_5_0", compile(test.static_store, false, &shader));
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = root.Get();
        pso.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
        STEP("CreateComputePipelineState", dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)));
        if (test.uav_barrier) {
            shader.Reset();
            STEP("D3DCompile.second", compile(true, true, &shader));
            pso.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
            STEP("CreateComputePipelineState.second",
                dev->CreateComputePipelineState(&pso, IID_PPV_ARGS(&second_pipeline)));
        }
    }
    if (test.indirect) {
        D3D12_INDIRECT_ARGUMENT_DESC arg{};
        arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
        const D3D12_COMMAND_SIGNATURE_DESC desc = {sizeof(args), 1, &arg, 0};
        STEP("CreateCommandSignature.dispatch", dev->CreateCommandSignature(&desc, nullptr,
            IID_PPV_ARGS(&indirect)));
    }

    STEP("CreateCommandAllocator.prep", dev->CreateCommandAllocator(
        D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&prep_alloc)));
    STEP("CreateCommandList.prep", dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
        prep_alloc.Get(), nullptr, IID_PPV_ARGS(&prep)));
    ID3D12Resource *primed = test.static_store ? output.Get() : intermediate.Get();
    RECORD("ResourceBarrier.prime-to-copy", transition(prep.Get(), primed,
        D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST));
    RECORD("CopyBufferRegion.prime", prep->CopyBufferRegion(
        primed, 0, upload.Get(), test.static_store ? 0 : src_offset, copy_bytes));
    RECORD("ResourceBarrier.prime-to-common", transition(prep.Get(), primed,
        D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON));
    STEP("Close.prep", prep->Close());

    STEP("CreateCommandAllocator.work", dev->CreateCommandAllocator(work_type, IID_PPV_ARGS(&work_alloc)));
    STEP("CreateCommandList.work", dev->CreateCommandList(0, work_type, work_alloc.Get(),
        nullptr, IID_PPV_ARGS(&work)));
    if (test.shader) {
        /* The buffer promoted on the preparation list decays to COMMON. */
        RECORD("ResourceBarrier.common-to-uav", transition(work.Get(), output.Get(),
            D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
        RECORD("SetPipelineState", work->SetPipelineState(pipeline.Get()));
        RECORD("SetComputeRootSignature", work->SetComputeRootSignature(root.Get()));
        RECORD("SetComputeRootUnorderedAccessView", work->SetComputeRootUnorderedAccessView(
            0, output->GetGPUVirtualAddress()));
        if (!test.static_store) {
            RECORD("SetComputeRootShaderResourceView", work->SetComputeRootShaderResourceView(
                1, intermediate->GetGPUVirtualAddress()));
            RECORD("SetComputeRootConstantBufferView", work->SetComputeRootConstantBufferView(
                2, upload->GetGPUVirtualAddress() + constants_offset));
        }
        if (test.indirect)
            RECORD("ExecuteIndirect.dispatch", work->ExecuteIndirect(indirect.Get(), 1,
                upload.Get(), args_offset, nullptr, 0));
        else
            RECORD("Dispatch", work->Dispatch(test.static_store ? 1 : 4,1,1));
        if (test.uav_barrier) {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            barrier.UAV.pResource = output.Get();
            RECORD("ResourceBarrier.uav", work->ResourceBarrier(1, &barrier));
            RECORD("SetPipelineState.second", work->SetPipelineState(second_pipeline.Get()));
            RECORD("Dispatch.overwrite", work->Dispatch(1,1,1));
        }
        RECORD("ResourceBarrier.uav-to-common", transition(work.Get(), output.Get(),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON));
    } else {
        RECORD("CopyBufferRegion.compute", work->CopyBufferRegion(output.Get(), 0,
            intermediate.Get(), 0, copy_bytes));
    }
    STEP("Close.work", work->Close());
    STEP("CreateCommandAllocator.readback", dev->CreateCommandAllocator(
        D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&read_alloc)));
    STEP("CreateCommandList.readback", dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY,
        read_alloc.Get(), nullptr, IID_PPV_ARGS(&read)));
    RECORD("CopyBufferRegion.readback", read->CopyBufferRegion(staging.Get(), 0,
        output.Get(), 0, copy_bytes));
    STEP("Close.readback", read->Close());

    /* Once submitted, preserve in-flight resources on a broken fence path. */
    const auto submitted = [name](const char *op, HRESULT status) {
        if (FAILED(step(name, op, status))) {
            std::puts("RESULT d3d12-compute-678 FAIL");
            std::fflush(stdout);
            ExitProcess(1);
        }
    };
    const auto execute = [&](ID3D12CommandQueue *queue, ID3D12GraphicsCommandList *list, const char *op) {
        ID3D12CommandList *command = list;
        queue->ExecuteCommandLists(1, &command);
        submitted(op, dev->GetDeviceRemovedReason());
    };
    execute(direct.Get(), prep.Get(), "ExecuteCommandLists.direct");
    submitted("Signal.direct.1", direct->Signal(fence.Get(), 1));
    if (test.separate_compute_queue)
        submitted("Wait.compute.1", compute->Wait(fence.Get(), 1));
    execute(compute.Get(), work.Get(), test.separate_compute_queue ?
        "ExecuteCommandLists.compute" : "ExecuteCommandLists.direct-work");
    submitted(test.separate_compute_queue ? "Signal.compute.2" : "Signal.direct.2",
        compute->Signal(fence.Get(), 2));
    submitted("Wait.copy.2", copy->Wait(fence.Get(), 2));
    execute(copy.Get(), read.Get(), "ExecuteCommandLists.copy");
    submitted("Signal.copy.3", copy->Signal(fence.Get(), 3));
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    submitted("CreateEvent.fence", event ? S_OK : HRESULT_FROM_WIN32(GetLastError()));
    submitted("SetEventOnCompletion.copy.3", fence->SetEventOnCompletion(3, event));
    DWORD wait = WaitForSingleObject(event, 5000);
    submitted("WaitForSingleObject.copy.3", wait == WAIT_OBJECT_0 ? S_OK :
        HRESULT_FROM_WIN32(wait == WAIT_FAILED ? GetLastError() : ERROR_TIMEOUT));
    submitted("GetCompletedValue.copy.3", fence->GetCompletedValue() == 3 ? S_OK : E_FAIL);
    CloseHandle(event);

    D3D12_RANGE range = {0,copy_bytes};
    STEP("Map.readback", staging->Map(0, &range, &mapped));
    UINT observed[4];
    std::memcpy(observed, mapped, sizeof(observed));
    D3D12_RANGE no_writes = {0,0};
    RECORD("Unmap.readback", staging->Unmap(0, &no_writes));
    std::printf("VALUES case=%s got=%u,%u,%u,%u expect=%u,%u,%u,%u\n", name,
        observed[0], observed[1], observed[2], observed[3],
        test.expected[0], test.expected[1], test.expected[2], test.expected[3]);
    return step(name, "Readback.compare", std::memcmp(observed, test.expected, sizeof(observed)) ?
        E_FAIL : S_OK);
#undef RECORD
#undef STEP
}

int main(int argc, char **argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "--compile-only")) {
        ComPtr<ID3DBlob> blob;
        const HRESULT general = step("shader", "D3DCompile.root-views", compile(false, false, &blob));
        blob.Reset();
        const HRESULT bounded = step("shader", "D3DCompile.uav-store", compile(true, false, &blob));
        const bool ok = SUCCEEDED(general) && SUCCEEDED(bounded);
        probe_result(stdout, "d3d12-compute-678 shaders", ok);
        return !ok;
    }
    const int identity = probe_reference_identity(argc, argv);
    if (identity >= 0) return identity;
    probe_options options{};
    if (!probe_parse(argc, argv, nullptr, nullptr, &options)) return 2;
    ComPtr<ID3D12Device> device;
    HRESULT hr = step("setup", "D3D12CreateDevice",
        probe_d3d12_create(options.adapter, D3D_FEATURE_LEVEL_11_0, &device, nullptr));
    bool ok = SUCCEEDED(hr);
    if (ok) {
        for (const auto &test : cases) {
            hr = run_case(device.Get(), test);
            probe_result(stdout, test.name, SUCCEEDED(hr));
            ok = ok && SUCCEEDED(hr);
        }
    }
    probe_result(stdout, "d3d12-compute-678", ok);
    return probe_finish(stdout, !ok);
}
