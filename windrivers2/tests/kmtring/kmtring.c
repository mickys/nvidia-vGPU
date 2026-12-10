/* SPDX-License-Identifier: MIT */
#define WIN32_LEAN_AND_MEAN
#include "kmtring.h"
#include <winternl.h>
#include <d3dkmthk.h>
#include <inttypes.h>
#include <string.h>

#if !defined(__x86_64__) && !defined(_M_X64)
#error kmtring uses the Windows x64 syscall ABI
#endif

#define KMT(name, bytes) KMT_##name,
enum kmt_id {
#include "exports.inc"
    KMT_COUNT
};
#undef KMT

static const struct {
    const char *name;
    size_t bytes;
} exports[] = {
#define KMT(name, bytes) {#name, bytes},
#include "exports.inc"
#undef KMT
};

enum { WIN32U, GDI32, MODULE_COUNT, RING_CAPACITY = 64, STUB_BYTES = 32 };

struct record {
    uint64_t sequence;
    enum kmt_id id;
    DWORD thread;
    LONG status;
    char detail[128];
};

static kmtring_original originals[MODULE_COUNT][KMT_COUNT];
static kmtring_observer observer;
static INIT_ONCE install_once = INIT_ONCE_STATIC_INIT;
static unsigned installed;
static SRWLOCK ring_lock = SRWLOCK_INIT;
static struct record ring[RING_CAPACITY];
static uint64_t completed;

static BOOL read_local(void *out, const void *in, size_t bytes)
{
    SIZE_T copied;
    return in && ReadProcessMemory(GetCurrentProcess(), in, out, bytes, &copied) &&
        copied == bytes;
}

static void describe(struct record *record, const void *argument)
{
/* D3DKMT uses ULONG and UINT interchangeably across these SDK types. */
#define READ(type) type a; if (!read_local(&a, argument, sizeof(a))) break
#define DETAIL(...) snprintf(record->detail, sizeof(record->detail), __VA_ARGS__)
#define HANDLE_DETAIL(label, handle) DETAIL(label "=0x%08x", (unsigned)(handle))
    switch (record->id) {
    case KMT_Escape: {
        READ(D3DKMT_ESCAPE);
        DETAIL("adapter=0x%08x device=0x%08x context=0x%08x private_bytes=%u type=%u",
               a.hAdapter, a.hDevice, a.hContext, a.PrivateDriverDataSize, a.Type);
        break;
    }
    case KMT_QueryAdapterInfo: {
        READ(D3DKMT_QUERYADAPTERINFO);
        DETAIL("adapter=0x%08x private_bytes=%u type=%u", a.hAdapter,
               a.PrivateDriverDataSize, a.Type);
        break;
    }
    case KMT_OpenAdapterFromHdc: {
        READ(D3DKMT_OPENADAPTERFROMHDC);
        HANDLE_DETAIL("adapter", a.hAdapter);
        break;
    }
    case KMT_OpenAdapterFromLuid: {
        READ(D3DKMT_OPENADAPTERFROMLUID);
        HANDLE_DETAIL("adapter", a.hAdapter);
        break;
    }
    case KMT_CloseAdapter: {
        READ(D3DKMT_CLOSEADAPTER);
        HANDLE_DETAIL("adapter", a.hAdapter);
        break;
    }
    case KMT_CreateDevice: {
        READ(D3DKMT_CREATEDEVICE);
        DETAIL("adapter=0x%08x device=0x%08x command_bytes=%u",
               a.hAdapter, a.hDevice, a.CommandBufferSize);
        break;
    }
    case KMT_DestroyDevice: {
        READ(D3DKMT_DESTROYDEVICE);
        HANDLE_DETAIL("device", a.hDevice);
        break;
    }
    case KMT_CreateContext: {
        READ(D3DKMT_CREATECONTEXT);
        DETAIL("device=0x%08x context=0x%08x private_bytes=%u",
               a.hDevice, a.hContext, a.PrivateDriverDataSize);
        break;
    }
    case KMT_CreateContextVirtual: {
        READ(D3DKMT_CREATECONTEXTVIRTUAL);
        DETAIL("device=0x%08x context=0x%08x private_bytes=%u",
               a.hDevice, a.hContext, a.PrivateDriverDataSize);
        break;
    }
    case KMT_DestroyContext: {
        READ(D3DKMT_DESTROYCONTEXT);
        HANDLE_DETAIL("context", a.hContext);
        break;
    }
    case KMT_CreateAllocation:
    case KMT_CreateAllocation2: {
        READ(D3DKMT_CREATEALLOCATION);
        DETAIL("device=0x%08x resource=0x%08x allocations=%u private_bytes=%u runtime_bytes=%u",
               a.hDevice, a.hResource, a.NumAllocations, a.PrivateDriverDataSize,
               a.PrivateRuntimeDataSize);
        break;
    }
    case KMT_DestroyAllocation:
    case KMT_DestroyAllocation2: {
        READ(D3DKMT_DESTROYALLOCATION);
        DETAIL("device=0x%08x resource=0x%08x allocations=%u",
               a.hDevice, a.hResource, a.AllocationCount);
        break;
    }
    case KMT_CreatePagingQueue: {
        READ(D3DKMT_CREATEPAGINGQUEUE);
        DETAIL("device=0x%08x paging_queue=0x%08x sync=0x%08x",
               a.hDevice, a.hPagingQueue, a.hSyncObject);
        break;
    }
    case KMT_CreateSynchronizationObject2: {
        READ(D3DKMT_CREATESYNCHRONIZATIONOBJECT2);
        DETAIL("device=0x%08x sync=0x%08x", a.hDevice, a.hSyncObject);
        break;
    }
    case KMT_WaitForSynchronizationObjectFromCpu: {
        READ(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU);
        D3DKMT_HANDLE first = 0;
        if (a.ObjectCount)
            read_local(&first, a.ObjectHandleArray, sizeof(first));
        DETAIL("device=0x%08x objects=%u first_sync=0x%08x",
               a.hDevice, a.ObjectCount, first);
        break;
    }
    case KMT_WaitForSynchronizationObjectFromGpu: {
        READ(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU);
        D3DKMT_HANDLE first = 0;
        if (a.ObjectCount)
            read_local(&first, a.ObjectHandleArray, sizeof(first));
        DETAIL("context=0x%08x objects=%u first_sync=0x%08x",
               a.hContext, a.ObjectCount, first);
        break;
    }
    case KMT_MakeResident: {
        READ(D3DDDI_MAKERESIDENT);
        DETAIL("paging_queue=0x%08x allocations=%u", a.hPagingQueue, a.NumAllocations);
        break;
    }
    case KMT_MapGpuVirtualAddress: {
        READ(D3DDDI_MAPGPUVIRTUALADDRESS);
        DETAIL("paging_queue=0x%08x allocation=0x%08x pages=%" PRIu64,
               a.hPagingQueue, a.hAllocation, (uint64_t)a.SizeInPages);
        break;
    }
    case KMT_SubmitCommand: {
        READ(D3DKMT_SUBMITCOMMAND);
        DETAIL("context=0x%08x command_bytes=%u private_bytes=%u",
               a.BroadcastContextCount ? a.BroadcastContext[0] : 0,
               a.CommandLength, a.PrivateDriverDataSize);
        break;
    }
    case KMT_SubmitCommandToHwQueue: {
        READ(D3DKMT_SUBMITCOMMANDTOHWQUEUE);
        DETAIL("queue=0x%08x command_bytes=%u private_bytes=%u",
               a.hHwQueue, a.CommandLength, a.PrivateDriverDataSize);
        break;
    }
    default:
        break;
    }
#undef HANDLE_DETAIL
#undef DETAIL
#undef READ
}

static LONG forward(unsigned module, enum kmt_id id, void *argument)
{
    const DWORD incoming = GetLastError();
    struct record record = {.id = id, .thread = GetCurrentThreadId()};
    kmtring_original original = originals[module][id];

    SetLastError(incoming);
    record.status = observer ? observer(exports[id].name, exports[id].bytes, argument, original)
                             : original(argument);
    const DWORD outgoing = GetLastError();

    describe(&record, argument);
    AcquireSRWLockExclusive(&ring_lock);
    record.sequence = completed + 1;
    ring[completed % RING_CAPACITY] = record;
    ++completed;
    ReleaseSRWLockExclusive(&ring_lock);
    SetLastError(outgoing);
    return record.status;
}

#define KMT(name, bytes) \
    static LONG WINAPI win32u_##name(void *arg) { return forward(WIN32U, KMT_##name, arg); } \
    static LONG WINAPI gdi32_##name(void *arg) { return forward(GDI32, KMT_##name, arg); }
#include "exports.inc"
#undef KMT

static const kmtring_original hooks[MODULE_COUNT][KMT_COUNT] = {
    [WIN32U] = {
#define KMT(name, bytes) win32u_##name,
#include "exports.inc"
#undef KMT
    },
    [GDI32] = {
#define KMT(name, bytes) gdi32_##name,
#include "exports.inc"
#undef KMT
    },
};

static BOOL is_syscall_stub(const unsigned char stub[STUB_BYTES])
{
    static const unsigned char head[] = {0x4c, 0x8b, 0xd1, 0xb8};
    static const unsigned char tail[] = {
        0xf6, 0x04, 0x25, 0x08, 0x03, 0xfe, 0x7f, 0x01,
        0x75, 0x03, 0x0f, 0x05, 0xc3, 0xcd, 0x2e, 0xc3
    };
    static const unsigned char wine_tail[] = {
        0xf6, 0x04, 0x25, 0x08, 0x03, 0xfe, 0x7f, 0x01,
        0x75, 0x03, 0x0f, 0x05, 0xc3, 0xeb, 0x01, 0xc3,
        0xff, 0x14, 0x25, 0x00, 0x10, 0xfe, 0x7f, 0xc3
    };
    static const unsigned char direct[] = {0x0f, 0x05, 0xc3};
    return !memcmp(stub, head, sizeof(head)) &&
        (!memcmp(stub + 8, tail, sizeof(tail)) ||
         !memcmp(stub + 8, wine_tail, sizeof(wine_tail)) ||
         (!memcmp(stub + 8, direct, sizeof(direct)) && (stub[11] == 0x90 || stub[11] == 0xcc)));
}

static BOOL CALLBACK install(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    (void)once;
    (void)parameter;
    (void)context;
    const HMODULE modules[] = {LoadLibraryW(L"win32u.dll"), LoadLibraryW(L"gdi32.dll")};
    const char *prefixes[] = {"NtGdiDdDDI", "D3DKMT"};
    unsigned char *entries[MODULE_COUNT][KMT_COUNT] = {0};
    const size_t bytes = MODULE_COUNT * KMT_COUNT * STUB_BYTES;
    unsigned char *tramp = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!tramp)
        return TRUE;

    for (unsigned module = 0; module < MODULE_COUNT; ++module) {
        if (!modules[module])
            continue;
        for (unsigned i = 0; i < KMT_COUNT; ++i) {
            char symbol[96];
            snprintf(symbol, sizeof(symbol), "%s%s", prefixes[module], exports[i].name);
            unsigned char *entry = (unsigned char *)(uintptr_t)GetProcAddress(modules[module], symbol);
            unsigned char *slot = tramp + (module * KMT_COUNT + i) * STUB_BYTES;
            if (read_local(slot, entry, STUB_BYTES) && is_syscall_stub(slot))
                entries[module][i] = entry;
        }
    }

    DWORD previous;
    if (!VirtualProtect(tramp, bytes, PAGE_EXECUTE_READ, &previous)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return TRUE;
    }
    FlushInstructionCache(GetCurrentProcess(), tramp, bytes);
    for (unsigned module = 0; module < MODULE_COUNT; ++module) {
        for (unsigned i = 0; i < KMT_COUNT; ++i) {
            unsigned char *entry = entries[module][i];
            unsigned char *slot = tramp + (module * KMT_COUNT + i) * STUB_BYTES;
            unsigned char jump[] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
            /* An alias of an already patched entry no longer matches. */
            if (!entry || memcmp(entry, slot, sizeof(jump)) ||
                !VirtualProtect(entry, sizeof(jump), PAGE_EXECUTE_READWRITE, &previous))
                continue;
            originals[module][i] = (kmtring_original)(uintptr_t)slot;
            memcpy(jump + 2, &hooks[module][i], sizeof(hooks[module][i]));
            memcpy(entry, jump, sizeof(jump));
            FlushInstructionCache(GetCurrentProcess(), entry, sizeof(jump));
            VirtualProtect(entry, sizeof(jump), previous, &previous);
            ++installed;
        }
    }
    if (!installed)
        VirtualFree(tramp, 0, MEM_RELEASE);
    return TRUE;
}

unsigned kmtring_install(void)
{
    InitOnceExecuteOnce(&install_once, install, NULL, NULL);
    return installed;
}

void kmtring_set_observer(kmtring_observer callback)
{
    observer = callback;
}

BOOL kmtring_is_hooked(const char *name)
{
    for (unsigned i = 0; i < KMT_COUNT; ++i)
        if (!strcmp(exports[i].name, name))
            return originals[WIN32U][i] || originals[GDI32][i];
    return FALSE;
}

uint64_t kmtring_count(void)
{
    AcquireSRWLockShared(&ring_lock);
    const uint64_t count = completed;
    ReleaseSRWLockShared(&ring_lock);
    return count;
}

void kmtring_dump_last(size_t count, FILE *out)
{
    struct record records[RING_CAPACITY];
    AcquireSRWLockShared(&ring_lock);
    if (count > RING_CAPACITY)
        count = RING_CAPACITY;
    if (count > completed)
        count = (size_t)completed;
    for (size_t i = 0; i < count; ++i)
        records[i] = ring[(completed - count + i) % RING_CAPACITY];
    ReleaseSRWLockShared(&ring_lock);

    for (size_t i = 0; i < count; ++i) {
        const struct record *r = &records[i];
        fprintf(out, "KMT seq=%" PRIu64 " tid=%lu call=D3DKMT%s ntstatus=0x%08lx arg_bytes=%zu%s%s\n",
            r->sequence, (unsigned long)r->thread, exports[r->id].name,
            (unsigned long)(DWORD)r->status, exports[r->id].bytes,
            r->detail[0] ? " " : "", r->detail);
    }
}
