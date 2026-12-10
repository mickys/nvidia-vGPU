// SPDX-License-Identifier: MIT
#pragma once

// Adapted from the project's d3d_first_627 KMT trace. Only this process's
// Windows win32u thunks are instrumented. Record names and return statuses.
#define OSVGPU_KMT_NAMES(X) \
 X(AcquireKeyedMutex) X(CloseAdapter) X(CreateAllocation) X(CreateContext) \
 X(CreateContextVirtual) X(CreateDevice) X(CreateHwQueue) X(CreatePagingQueue) \
 X(CreateSynchronizationObject) X(DestroyAllocation) X(DestroyAllocation2) \
 X(DestroyContext) X(DestroyDevice) X(DestroyHwQueue) X(DestroyPagingQueue) \
 X(DestroySynchronizationObject) X(EnumAdapters) X(EnumAdapters2) X(EnumAdapters3) \
 X(Escape) X(FreeGpuVirtualAddress) X(GetDeviceState) X(GetSharedPrimaryHandle) \
 X(Lock) X(Lock2) X(MakeResident) X(MapGpuVirtualAddress) X(MarkDeviceAsError) \
 X(OpenAdapterFromDeviceName) X(OpenAdapterFromHdc) X(OpenAdapterFromLuid) \
 X(OpenResource) X(OpenResourceFromNtHandle) X(OpenSynchronizationObject) \
 X(QueryAdapterInfo) X(QueryAllocationResidency) X(QueryResourceInfo) \
 X(QueryVideoMemoryInfo) X(Render) \
 X(ReserveGpuVirtualAddress) X(SetAllocationPriority) \
 X(SignalSynchronizationObject) X(SubmitCommand) X(SubmitCommandToHwQueue) \
 X(SubmitSignalSyncObjectsToHwQueue) X(SubmitWaitForSyncObjectsToHwQueue) \
 X(Unlock) X(Unlock2) X(WaitForSynchronizationObject) \
 X(WaitForSynchronizationObjectFromCpu) X(WaitForSynchronizationObjectFromGpu) \
 X(CreateSynchronizationObject2) X(SignalSynchronizationObject2) \
 X(WaitForSynchronizationObject2) X(Evict) X(UpdateGpuVirtualAddress) \
 X(SetContextSchedulingPriority) X(QueryStatistics) X(GetContextSchedulingPriority) \
 X(OfferAllocations) X(ReclaimAllocations2) X(OpenSyncObjectFromNtHandle2)

namespace kmt_trace {
enum {
#define X(name) Index_##name,
    OSVGPU_KMT_NAMES(X)
#undef X
    Count,
};
constexpr const char *names[] = {
#define X(name) #name,
    OSVGPU_KMT_NAMES(X)
#undef X
};
using Call = LONG (WINAPI *)(void *);
Call original[Count];
SRWLOCK lock = SRWLOCK_INIT;
struct Entry {
    unsigned long long sequence;
    unsigned index;
    DWORD thread;
    LONG status;
    bool complete;
};
Entry recent[20];
unsigned long long sequence;

static LONG invoke(unsigned index, void *arg)
{
    AcquireSRWLockExclusive(&lock);
    const auto id = ++sequence;
    auto &entry = recent[(id - 1) % 20];
    entry = {id, index, GetCurrentThreadId(), 0, false};
    ReleaseSRWLockExclusive(&lock);

    const LONG status = original[index](arg);
    AcquireSRWLockExclusive(&lock);
    if (entry.sequence == id) {
        entry.status = status;
        entry.complete = true;
    }
    ReleaseSRWLockExclusive(&lock);
    return status;
}

#define X(name) static LONG WINAPI hook_##name(void *arg) { return invoke(Index_##name, arg); }
OSVGPU_KMT_NAMES(X)
#undef X
static const Call hooks[] = {
#define X(name) hook_##name,
    OSVGPU_KMT_NAMES(X)
#undef X
};
#undef OSVGPU_KMT_NAMES

static unsigned install()
{
    const auto win32u = LoadLibraryW(L"win32u.dll");
    constexpr unsigned StubBytes = 32;
    if (!win32u)
        return 0;
    auto *tramp = static_cast<unsigned char *>(VirtualAlloc(nullptr, Count * StubBytes,
                                                            MEM_COMMIT | MEM_RESERVE,
                                                            PAGE_EXECUTE_READWRITE));
    if (!tramp)
        return 0;
    unsigned installed = 0;
    for (unsigned i = 0; i != Count; ++i) {
        char symbol[128];
        std::snprintf(symbol, sizeof(symbol), "NtGdiDdDDI%s", names[i]);
        const auto address = GetProcAddress(win32u, symbol);
        unsigned char stub[StubBytes];
        SIZE_T read = 0;
        // Match the standard x64 syscall and shared-user-data fallback stub.
        constexpr unsigned char head[] = {0x4c, 0x8b, 0xd1, 0xb8};
        constexpr unsigned char tail[] = {0xf6, 0x04, 0x25, 0x08, 0x03, 0xfe, 0x7f,
                                          0x01, 0x75, 0x03, 0x0f, 0x05, 0xc3,
                                          0xcd, 0x2e, 0xc3};
        if (!address || !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void *>(address),
                                           stub, sizeof(stub), &read) ||
            read != sizeof(stub) || std::memcmp(stub, head, sizeof(head)) ||
            std::memcmp(stub + 8, tail, sizeof(tail)))
            continue;
        auto *copy = tramp + i * StubBytes;
        std::memcpy(copy, stub, 8 + sizeof(tail));
        FlushInstructionCache(GetCurrentProcess(), copy, 8 + sizeof(tail));
        original[i] = reinterpret_cast<Call>(copy);
        auto *target = reinterpret_cast<void *>(address);
        unsigned char jump[] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
        std::memcpy(jump + 2, &hooks[i], sizeof(hooks[i]));
        DWORD old;
        if (!VirtualProtect(target, sizeof(jump), PAGE_EXECUTE_READWRITE, &old))
            continue;
        std::memcpy(target, jump, sizeof(jump));
        FlushInstructionCache(GetCurrentProcess(), target, sizeof(jump));
        VirtualProtect(target, sizeof(jump), old, &old);
        ++installed;
    }
    return installed;
}

static void dump()
{
    Entry snapshot[20];
    AcquireSRWLockShared(&lock);
    const auto last = sequence;
    std::memcpy(snapshot, recent, sizeof(snapshot));
    ReleaseSRWLockShared(&lock);
    const auto first = last > 20 ? last - 19 : 1;
    for (auto id = first; id <= last; ++id) {
        const auto &entry = snapshot[(id - 1) % 20];
        std::printf("KMT #%llu %s tid=%lu %s0x%08lx\n", id, names[entry.index],
                    entry.thread, entry.complete ? "status=" : "pending status=",
                    static_cast<unsigned long>(entry.status));
    }
}
} // namespace kmt_trace
