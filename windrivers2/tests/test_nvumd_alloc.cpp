// SPDX-License-Identifier: MIT
// NVIDIA's CUDA allocation descriptor through D3DKMT on osvgpu (card #596).
//
// NVIDIA's 539.72 user-mode CUDA library creates its allocations with a packed
// 0x24E-byte private descriptor (include/osvgpu/nvumd_alloc.h). This program
// sends descriptors of that layout, built here from the measured fields (no
// NVIDIA bytes), with D3DKMTCreateAllocation2, maps each with
// D3DKMTMapGpuVirtualAddress, makes it resident, frees the GPU VA and then
// destroys it:
//
//   device    kind 0x800, 2 MiB, no pSystemMem
//   system    kind 0x01000000, 2 MiB, pSystemMem = the program's own pages
//             (the library's push buffers and fixed-address buffers)
//
// It then repeats both in the old destroy-then-free order and prints the free
// status as an unjudged "order=" line.
//
// For both the descriptor must come back unchanged (the library reads it after
// the call) and the miniport's CreateAllocationNvumdTrace must name the kind
// and page count. Then the library's default push buffer (card #602):
//
//   32mib     kind 0x01000000, 32 MiB (8192 pages), pSystemMem = own pages
//   58mib     kind 0x800, 0x3a00000 (14848 pages), the request of card #607
//   64mib     kind 0x800, 64 MiB (16384 pages, 32 PFN tables), the new limit
//
// Then three descriptors must be refused: a size that is not page aligned, an
// unknown kind, and 64 MiB + 4 KiB (one page over the 16384-page limit). The
// last must leave CreateAllocationNvumdRefusedBytesTrace = 0x4001000.
//
// First, Windows' statistics must show the 1 GiB aperture commit limit of
// GPU-MMU builds (card #607; 256 MiB before).
//
// Needs a miniport built with OSVGPU_INTERNAL_GPUMMU=1 (profile d3d12-probe).
// No context and no submission: nothing reaches the GPU.
// Exit 0: every case passed. 1: a case failed. 2: setup failed.
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <bcrypt.h>
#include <dxgi1_4.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "osvgpu_vulkan_wddm.hpp"
#include "osvgpu/nvumd_alloc.h"

namespace {

constexpr wchar_t trace_key[] = L"SYSTEM\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters";
constexpr UINT two_mib = 2u * 1024u * 1024u;
constexpr UINT nvumd_flags = 0x40001u; // CreateResource | AllowNotZeroed, as the library sends

bool read_trace(const wchar_t *name, unsigned long long &value)
{
    DWORD bytes = sizeof(value);
    value = 0;
    return RegGetValueW(HKEY_LOCAL_MACHINE, trace_key, name, RRF_RT_REG_QWORD, nullptr,
               &value, &bytes) == ERROR_SUCCESS;
}

void print_own_hash()
{
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    unsigned char digest[32] = {};
    bool ok = length > 0 && length < MAX_PATH;
    HANDLE file = ok ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr) : INVALID_HANDLE_VALUE;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    ok = file != INVALID_HANDLE_VALUE &&
        BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    static unsigned char chunk[65536];
    DWORD got = 0;
    while (ok && ReadFile(file, chunk, sizeof(chunk), &got, nullptr) && got)
        ok = BCryptHashData(hash, chunk, got, 0) == 0;
    ok = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash)
        BCryptDestroyHash(hash);
    if (algorithm)
        BCryptCloseAlgorithmProvider(algorithm, 0);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    std::printf("exe_sha256=");
    for (unsigned char byte : digest)
        std::printf("%02x", ok ? byte : 0u);
    std::printf("%s\n", ok ? "" : " (not computed)");
    std::fflush(stdout);
}

NTSTATUS report(const char *call, NTSTATUS status)
{
    std::printf("kmt=%s status=0x%08lx\n", call, static_cast<unsigned long>(status));
    std::fflush(stdout);
    return status;
}

void put32(unsigned char *d, UINT offset, uint32_t v)
{
    std::memcpy(d + offset, &v, sizeof(v));
}

// A descriptor with the measured constant fields and the given kind and size.
void build_descriptor(unsigned char (&d)[OSVGPU_NVUMD_ALLOC_DESC_BYTES], uint32_t kind,
    unsigned long long bytes)
{
    std::memset(d, 0, sizeof(d));
    put32(d, 0x00, OSVGPU_NVUMD_SIGNATURE);
    put32(d, 0x04, OSVGPU_NVUMD_ALLOC_VERSION);
    put32(d, 0x08, OSVGPU_NVUMD_ALLOC_DESC_BYTES);
    put32(d, 0x0C, OSVGPU_NVUMD_REQUEST_TAG);
    put32(d, OSVGPU_NVUMD_ALLOC_KIND_OFFSET, kind);
    d[0x16] = 4;
    d[0x28] = 0x42;
    std::memcpy(d + OSVGPU_NVUMD_ALLOC_SIZE_OFFSET, &bytes, sizeof(bytes));
    std::memcpy(d + 0x10E, &bytes, sizeof(bytes));
}

struct session {
    D3DKMT_HANDLE adapter = 0, device = 0, paging_queue = 0, paging_sync = 0;
};

bool wait_paging(const session &s, UINT64 value)
{
    if (!value)
        return true;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait{};
    wait.hDevice = s.device;
    wait.ObjectCount = 1;
    wait.ObjectHandleArray = &s.paging_sync;
    wait.FenceValueArray = &value;
    return report("WaitPaging", D3DKMTWaitForSynchronizationObjectFromCpu(&wait)) == STATUS_SUCCESS;
}

NTSTATUS create(const session &s, unsigned char (&d)[OSVGPU_NVUMD_ALLOC_DESC_BYTES],
    const void *system_memory, D3DKMT_HANDLE &resource, D3DKMT_HANDLE &allocation)
{
    D3DDDI_ALLOCATIONINFO2 info{};
    info.pSystemMem = system_memory;
    info.pPrivateDriverData = d;
    info.PrivateDriverDataSize = sizeof(d);
    D3DKMT_CREATEALLOCATION args{};
    args.hDevice = s.device;
    args.NumAllocations = 1;
    args.pAllocationInfo2 = &info;
    std::memcpy(&args.Flags, &nvumd_flags, sizeof(nvumd_flags));
    const NTSTATUS status = report("CreateAllocation2", D3DKMTCreateAllocation2(&args));
    resource = args.hResource;
    allocation = info.hAllocation;
    return status;
}

void destroy(const session &s, D3DKMT_HANDLE resource, D3DKMT_HANDLE allocation, bool &ok)
{
    D3DKMT_DESTROYALLOCATION2 args{};
    args.hDevice = s.device;
    args.hResource = resource;
    if (!resource) {
        args.phAllocationList = &allocation;
        args.AllocationCount = 1;
    }
    if (report("DestroyAllocation2", D3DKMTDestroyAllocation2(&args)) != STATUS_SUCCESS)
        ok = false;
}

// One accepted case: create, check the descriptor and the trace, map, make resident, then
// tear down. Judged order: free the GPU VA while the allocation still exists, then destroy.
// free_first=false keeps the old destroy-then-free order and only prints what it returns.
bool accepted_case(const session &s, const char *name, uint32_t kind, void *system_memory,
    unsigned long long bytes = two_mib, bool free_first = true)
{
    unsigned char d[OSVGPU_NVUMD_ALLOC_DESC_BYTES], sent[OSVGPU_NVUMD_ALLOC_DESC_BYTES];
    build_descriptor(d, kind, bytes);
    std::memcpy(sent, d, sizeof(d));
    D3DKMT_HANDLE resource = 0, allocation = 0;
    if (create(s, d, system_memory, resource, allocation) != STATUS_SUCCESS || !allocation) {
        std::printf("nvumd case=%s create FAIL\n", name);
        return false;
    }
    bool ok = true;
    const bool unchanged = std::memcmp(d, sent, sizeof(d)) == 0;
    std::printf("nvumd case=%s descriptor %s\n", name, unchanged ? "unchanged" : "CHANGED");
    ok = ok && unchanged;
    unsigned long long trace = 0;
    const bool traced = read_trace(L"CreateAllocationNvumdTrace", trace);
    const unsigned long long want = (static_cast<unsigned long long>(kind) << 32) | (bytes / 4096u);
    std::printf("nvumd case=%s trace=0x%llx want=0x%llx\n", name, traced ? trace : 0ull, want);
    ok = ok && traced && trace == want;

    D3DDDI_MAPGPUVIRTUALADDRESS map{};
    map.hPagingQueue = s.paging_queue;
    map.hAllocation = allocation;
    map.SizeInPages = bytes / 4096u;
    map.Protection.Write = 1;
    NTSTATUS status = report("MapGpuVirtualAddress", D3DKMTMapGpuVirtualAddress(&map));
    const bool mapped = (status == STATUS_SUCCESS || status == STATUS_PENDING) &&
        wait_paging(s, map.PagingFenceValue) && map.VirtualAddress;
    ok = ok && mapped;
    if (mapped) {
        D3DDDI_MAKERESIDENT resident{};
        resident.hPagingQueue = s.paging_queue;
        resident.NumAllocations = 1;
        resident.AllocationList = &allocation;
        status = report("MakeResident", D3DKMTMakeResident(&resident));
        ok = ok && (status == STATUS_SUCCESS || status == STATUS_PENDING) &&
            wait_paging(s, resident.PagingFenceValue);
    }
    unsigned long long bind_status = 0, bind_pages = 0;
    read_trace(L"PrimaryBindStatusTrace", bind_status);
    read_trace(L"PrimaryBindPagesTrace", bind_pages);
    std::printf("nvumd case=%s gpu_va=0x%llx bind_status=0x%llx bind_pages=0x%llx\n", name,
        static_cast<unsigned long long>(map.VirtualAddress), bind_status, bind_pages);
    NTSTATUS free_status = STATUS_SUCCESS;
    D3DKMT_FREEGPUVIRTUALADDRESS free_va{};
    free_va.hAdapter = s.adapter;
    free_va.BaseAddress = map.VirtualAddress;
    free_va.Size = bytes;
    if (free_first && mapped)
        free_status = report("FreeGpuVirtualAddress", D3DKMTFreeGpuVirtualAddress(&free_va));
    destroy(s, resource, allocation, ok);
    if (!free_first && mapped)
        free_status = report("FreeGpuVirtualAddress", D3DKMTFreeGpuVirtualAddress(&free_va));
    ok = ok && free_status == STATUS_SUCCESS;
    if (!free_first) {
        std::printf("nvumd order=%s destroy-then-free free_status=0x%08lx (info, not judged)\n", name,
            static_cast<unsigned long>(free_status));
        return true;
    }
    std::printf("nvumd case=%s %s\n", name, ok ? "PASS" : "FAIL");
    return ok;
}

bool refused_case(const session &s, const char *name, uint32_t kind, unsigned long long bytes,
    void *system_memory)
{
    unsigned char d[OSVGPU_NVUMD_ALLOC_DESC_BYTES];
    build_descriptor(d, kind, bytes);
    D3DKMT_HANDLE resource = 0, allocation = 0;
    const NTSTATUS status = create(s, d, system_memory, resource, allocation);
    bool ok = status != STATUS_SUCCESS;
    if (status == STATUS_SUCCESS)
        destroy(s, resource, allocation, ok);
    std::printf("nvumd refuse=%s status=0x%08lx %s\n", name, static_cast<unsigned long>(status),
        status != STATUS_SUCCESS ? "PASS" : "FAIL");
    return status != STATUS_SUCCESS;
}

// Card #607: Windows' statistics for the adapter's aperture segment must show
// the 1 GiB commit limit of GPU-MMU builds. Prints every segment (info) and one
// judged line.
bool aperture_case(LUID luid)
{
    D3DKMT_QUERYSTATISTICS adapter_query{};
    adapter_query.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
    adapter_query.AdapterLuid = luid;
    if (report("QueryStatistics", D3DKMTQueryStatistics(&adapter_query)) != STATUS_SUCCESS) {
        std::puts("nvumd aperture commit_limit=0x0 want=0x40000000 FAIL");
        return false;
    }
    const ULONG segments = adapter_query.QueryResult.AdapterInformation.NbSegments;
    unsigned long long commit = 0;
    for (ULONG id = 0; id < segments; ++id) {
        D3DKMT_QUERYSTATISTICS q{};
        q.Type = D3DKMT_QUERYSTATISTICS_SEGMENT;
        q.AdapterLuid = luid;
        q.QuerySegment.SegmentId = id;
        if (D3DKMTQueryStatistics(&q) != STATUS_SUCCESS)
            continue;
        const D3DKMT_QUERYSTATISTICS_SEGMENT_INFORMATION &info = q.QueryResult.SegmentInformation;
        std::printf("nvumd segment=%lu aperture=%lu commit_limit=0x%llx committed=0x%llx "
            "resident=0x%llx (info)\n", id, info.Aperture, info.CommitLimit, info.BytesCommitted,
            info.BytesResident);
        if (info.Aperture)
            commit = info.CommitLimit;
    }
    const bool ok = commit == 0x40000000ull;
    std::printf("nvumd aperture commit_limit=0x%llx want=0x40000000 %s\n", commit,
        ok ? "PASS" : "FAIL");
    return ok;
}

int finish(int code)
{
    std::printf("RESULT nvumd alloc %s exit=%d\n", code == 0 ? "PASS" : "FAIL", code);
    std::printf("EXIT %d\n", code);
    std::fflush(stdout);
    return code;
}

} // namespace

int main()
{
    print_own_hash();
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))))
        return finish(2);
    LUID luid{};
    bool found = false;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; !found && factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && osvgpu_wddm_candidate(desc, desc.AdapterLuid)) {
            luid = desc.AdapterLuid;
            found = true;
        }
        adapter->Release();
    }
    factory->Release();
    if (!found) {
        std::puts("nvumd NO_ADAPTER");
        return finish(2);
    }
    session s;
    D3DKMT_OPENADAPTERFROMLUID open{};
    open.AdapterLuid = luid;
    if (report("OpenAdapterFromLuid", D3DKMTOpenAdapterFromLuid(&open)) != STATUS_SUCCESS)
        return finish(2);
    s.adapter = open.hAdapter;
    int code = 2;
    D3DKMT_CREATEDEVICE device{};
    device.hAdapter = s.adapter;
    if (report("CreateDevice", D3DKMTCreateDevice(&device)) == STATUS_SUCCESS) {
        s.device = device.hDevice;
        D3DKMT_CREATEPAGINGQUEUE queue{};
        queue.hDevice = s.device;
        queue.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
        void *system_memory = VirtualAlloc(nullptr, two_mib, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        void *large_memory = VirtualAlloc(nullptr, 16u * two_mib + 4096u, MEM_RESERVE | MEM_COMMIT,
            PAGE_READWRITE);
        if (system_memory && large_memory &&
            report("CreatePagingQueue", D3DKMTCreatePagingQueue(&queue)) == STATUS_SUCCESS) {
            s.paging_queue = queue.hPagingQueue;
            s.paging_sync = queue.hSyncObject;
            std::memset(system_memory, 0x5a, two_mib);
            bool ok = aperture_case(luid);
            ok = accepted_case(s, "device", OSVGPU_NVUMD_ALLOC_KIND_DEVICE, nullptr) && ok;
            ok = accepted_case(s, "system", OSVGPU_NVUMD_ALLOC_KIND_SYSTEM, system_memory) && ok;
            // Info only: the order the first native run used (device passed, system got 0xC000000D).
            accepted_case(s, "device-destroy-first", OSVGPU_NVUMD_ALLOC_KIND_DEVICE, nullptr, two_mib, false);
            accepted_case(s, "system-destroy-first", OSVGPU_NVUMD_ALLOC_KIND_SYSTEM, system_memory, two_mib, false);
            ok = refused_case(s, "unaligned", OSVGPU_NVUMD_ALLOC_KIND_DEVICE, two_mib + 0x800u,
                nullptr) && ok;
            ok = refused_case(s, "kind", 0x1234u, two_mib, nullptr) && ok;
            std::memset(large_memory, 0x5a, 16u * two_mib + 4096u);
            ok = accepted_case(s, "32mib", OSVGPU_NVUMD_ALLOC_KIND_SYSTEM, large_memory,
                16ull * two_mib) && ok;
            // Card #607: the library's 58 MiB device request; over 64 MiB is refused.
            ok = accepted_case(s, "58mib", OSVGPU_NVUMD_ALLOC_KIND_DEVICE, nullptr,
                0x3a00000ull) && ok;
            ok = accepted_case(s, "64mib", OSVGPU_NVUMD_ALLOC_KIND_DEVICE, nullptr,
                32ull * two_mib) && ok;
            ok = refused_case(s, "over64mib", OSVGPU_NVUMD_ALLOC_KIND_DEVICE,
                32ull * two_mib + 4096u, nullptr) && ok;
            unsigned long long refused_bytes = 0;
            const bool refused_traced = read_trace(L"CreateAllocationNvumdRefusedBytesTrace",
                refused_bytes);
            const bool refused_ok = refused_traced && refused_bytes == 32ull * two_mib + 4096u;
            std::printf("nvumd refuse=over64mib trace=0x%llx want=0x%llx %s\n",
                refused_traced ? refused_bytes : 0ull, 32ull * two_mib + 4096u,
                refused_ok ? "PASS" : "FAIL");
            ok = refused_ok && ok;
            code = ok ? 0 : 1;
            D3DDDI_DESTROYPAGINGQUEUE destroy_queue{};
            destroy_queue.hPagingQueue = s.paging_queue;
            report("DestroyPagingQueue", D3DKMTDestroyPagingQueue(&destroy_queue));
        }
        if (system_memory)
            VirtualFree(system_memory, 0, MEM_RELEASE);
        if (large_memory)
            VirtualFree(large_memory, 0, MEM_RELEASE);
        D3DKMT_DESTROYDEVICE destroy_device{s.device};
        report("DestroyDevice", D3DKMTDestroyDevice(&destroy_device));
    }
    D3DKMT_CLOSEADAPTER close{s.adapter};
    report("CloseAdapter", D3DKMTCloseAdapter(&close));
    return finish(code);
}
