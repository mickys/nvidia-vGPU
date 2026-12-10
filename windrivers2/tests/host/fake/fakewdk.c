/* SPDX-License-Identifier: MIT */
/* The fake kernel behind tests/host/fake/include (card PT-37): the services the
 * miniport imports. IRQL is thread-local and spinlocks can contend across
 * host threads. Other services still assume single-threaded tests. See fakewdk.h for what a
 * test controls and tests/host/README.md for the model and its limits. */
#include "fakewdk.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

void (*fake_fatal_hook)(const char *message);

void fake_fatal(const char *format, ...)
{
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (fake_fatal_hook)
        fake_fatal_hook(message);
    fprintf(stderr, "fakewdk: %s\n", message);
    abort();
}

/* Object kinds behind handles and dispatcher headers. */
enum { FAKE_EVENT = 0x45564e54, FAKE_MUTEX = 0x4d555458, FAKE_FAST_MUTEX = 0x46535458,
       FAKE_THREAD = 0x54485244, FAKE_KEY = 0x4b455920 };

/* ---- Clock ---------------------------------------------------------------- */
static ULONGLONG clock_100ns;
static NTSTATUS (*delay_hook)(void);

void fake_set_delay_hook(NTSTATUS (*hook)(void)) { delay_hook = hook; }
ULONGLONG fake_clock_100ns(void) { return clock_100ns; }
void fake_clock_advance_100ns(ULONGLONG ticks) { clock_100ns += ticks; }

LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER frequency)
{
    LARGE_INTEGER now;
    if (frequency)
        frequency->QuadPart = 10000000;
    now.QuadPart = (LONGLONG)clock_100ns;
    return now;
}
void KeQuerySystemTimePrecise(PLARGE_INTEGER time)
{
    /* 2026-01-01 in 100 ns units since 1601, plus the fake clock. */
    time->QuadPart = (LONGLONG)(134116992000000000ull + clock_100ns);
}
ULONGLONG KeQueryInterruptTimePrecise(PULONGLONG qpc)
{
    if (qpc)
        *qpc = clock_100ns;
    return clock_100ns;
}
void KeStallExecutionProcessor(ULONG microseconds) { clock_100ns += 10ull * microseconds; }
NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER interval)
{
    (void)mode;
    (void)alertable;
    if (interval->QuadPart < 0)
        clock_100ns += (ULONGLONG)-interval->QuadPart;
    return delay_hook ? delay_hook() : STATUS_SUCCESS;
}

/* ---- Fault injection ------------------------------------------------------ */
static struct { unsigned long calls, fail_at; int always; } faults[FAKE_FAULT_COUNT];

void fake_fault_once(fake_fault fault, unsigned nth)
{
    faults[fault].fail_at = faults[fault].calls + nth;
}
void fake_fault_always(fake_fault fault) { faults[fault].always = 1; }
void fake_fault_clear(fake_fault fault) { faults[fault].always = 0; faults[fault].fail_at = 0; }
unsigned long fake_calls(fake_fault fault) { return faults[fault].calls; }

static int fault_hit(fake_fault fault)
{
    const unsigned long call = ++faults[fault].calls;
    if (faults[fault].always)
        return 1;
    if (faults[fault].fail_at && call == faults[fault].fail_at) {
        faults[fault].fail_at = 0;
        return 1;
    }
    return 0;
}

/* ---- IRQL, processors -------------------------------------------------- */
static _Thread_local KIRQL irql;
static _Thread_local unsigned locks_held, critical_regions;
KIRQL fake_irql(void) { return irql; }
unsigned fake_locks_held(void) { return locks_held; }
KIRQL KeGetCurrentIrql(void) { return irql; }
ULONG KeQueryActiveProcessorCountEx(USHORT group) { (void)group; return 1; }
ULONG KeGetCurrentProcessorNumberEx(PPROCESSOR_NUMBER number)
{
    if (number)
        memset(number, 0, sizeof(*number));
    return 0;
}
NTSTATUS KeGetProcessorNumberFromIndex(ULONG index, PPROCESSOR_NUMBER number)
{
    if (index != 0)
        return STATUS_INVALID_PARAMETER;
    memset(number, 0, sizeof(*number));
    return STATUS_SUCCESS;
}
BOOLEAN ExIsProcessorFeaturePresent(ULONG feature) { (void)feature; return TRUE; }
void KeEnterCriticalRegion(void) { ++critical_regions; }
void KeLeaveCriticalRegion(void)
{
    if (!critical_regions)
        fake_fatal("KeLeaveCriticalRegion without KeEnterCriticalRegion");
    --critical_regions;
}

/* ---- Pool -------------------------------------------------------------- */
#define POOL_MAGIC 0x504f4f4cu
typedef struct pool_block {
    struct pool_block *next, *prev;
    SIZE_T bytes;
    ULONG tag, magic;
} __attribute__((aligned(16))) pool_block;
static pool_block pool_list = {&pool_list, &pool_list, 0, 0, 0};
static size_t pool_live;
size_t fake_pool_live(void) { return pool_live; }

PVOID ExAllocatePool2(POOL_FLAGS flags, SIZE_T bytes, ULONG tag)
{
    (void)flags;
    if (fault_hit(FAKE_FAULT_POOL))
        return NULL;
    pool_block *block = calloc(1, sizeof(*block) + (bytes ? bytes : 1));
    if (!block)
        fake_fatal("host out of memory for %zu pool bytes", (size_t)bytes);
    block->bytes = bytes;
    block->tag = tag;
    block->magic = POOL_MAGIC;
    block->next = pool_list.next;
    block->prev = &pool_list;
    pool_list.next->prev = block;
    pool_list.next = block;
    ++pool_live;
    return block + 1;
}
void ExFreePoolWithTag(PVOID p, ULONG tag)
{
    (void)tag;
    if (!p)
        fake_fatal("ExFreePool(NULL)");
    pool_block *block = (pool_block *)p - 1;
    if (block->magic != POOL_MAGIC)
        fake_fatal("free of a block that is not live pool: %p", p);
    block->magic = 0;
    block->prev->next = block->next;
    block->next->prev = block->prev;
    --pool_live;
    free(block);
}
void ExFreePool(PVOID p) { ExFreePoolWithTag(p, 0); }

/* ---- Physical memory ------------------------------------------------------ */
/* Guest physical address == host virtual address, so the RM fake can follow a
 * page frame number the driver hands it. */
PVOID MmSystemRangeStart = (PVOID)0x1000;
static PVOID physical_override_address;
static LONGLONG physical_override_value;

void fake_override_physical_address(PVOID address, LONGLONG value)
{
    physical_override_address = address;
    physical_override_value = value;
}

PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID address)
{
    PHYSICAL_ADDRESS physical;
    physical.QuadPart = physical_override_address && address == physical_override_address
        ? physical_override_value : (LONGLONG)(ULONG_PTR)address;
    return physical;
}
BOOLEAN MmIsAddressValid(PVOID address) { return address != NULL; }

#define CONTIGUOUS_MAGIC 0x434f4e54u
static size_t contiguous_live;
size_t fake_contiguous_live(void) { return contiguous_live; }
static PVOID contiguous_alloc(SIZE_T bytes)
{
    const SIZE_T rounded = (bytes + PAGE_SIZE - 1u) & ~(SIZE_T)(PAGE_SIZE - 1u);
    uint8_t *base = aligned_alloc(PAGE_SIZE, rounded + PAGE_SIZE);
    if (!base)
        fake_fatal("host out of memory for %zu contiguous bytes", (size_t)bytes);
    memset(base, 0, rounded + PAGE_SIZE);
    *(ULONG *)base = CONTIGUOUS_MAGIC;
    ++contiguous_live;
    return base + PAGE_SIZE;
}
PVOID MmAllocateContiguousMemorySpecifyCache(SIZE_T bytes, PHYSICAL_ADDRESS low,
    PHYSICAL_ADDRESS high, PHYSICAL_ADDRESS boundary, MEMORY_CACHING_TYPE cache)
{
    (void)low; (void)high; (void)boundary; (void)cache;
    if (fault_hit(FAKE_FAULT_CONTIGUOUS))
        return NULL;
    return contiguous_alloc(bytes);
}
PVOID MmAllocateContiguousMemory(SIZE_T bytes, PHYSICAL_ADDRESS high)
{
    PHYSICAL_ADDRESS zero = {0};
    return MmAllocateContiguousMemorySpecifyCache(bytes, zero, high, zero, MmCached);
}
void MmFreeContiguousMemory(PVOID address)
{
    uint8_t *base = (uint8_t *)address - PAGE_SIZE;
    if (!address || *(ULONG *)base != CONTIGUOUS_MAGIC)
        fake_fatal("MmFreeContiguousMemory of %p, not contiguous memory", address);
    *(ULONG *)base = 0;
    --contiguous_live;
    free(base);
}

static size_t mdl_live;
size_t fake_mdl_live(void) { return mdl_live; }
static PMDL mdl_describe(PVOID start, SIZE_T bytes, int allocated)
{
    const ULONG_PTR first = (ULONG_PTR)start & ~(ULONG_PTR)(PAGE_SIZE - 1u);
    const SIZE_T offset = (ULONG_PTR)start - first;
    const SIZE_T pages = (offset + bytes + PAGE_SIZE - 1u) / PAGE_SIZE;
    PMDL mdl = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MDL) + pages * sizeof(PFN_NUMBER),
                               'ldMF');
    if (!mdl)
        return NULL;
    mdl->StartVa = (PVOID)first;
    mdl->ByteOffset = (ULONG)offset;
    mdl->ByteCount = (ULONG)bytes;
    mdl->fake_pfns = (PFN_NUMBER *)(mdl + 1);
    mdl->fake_buffer = allocated ? start : NULL;
    for (SIZE_T i = 0; i < pages; ++i)
        mdl->fake_pfns[i] = (first >> PAGE_SHIFT) + i;
    return mdl;
}
PMDL MmAllocatePagesForMdlEx(PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high, PHYSICAL_ADDRESS skip,
                             SIZE_T bytes, MEMORY_CACHING_TYPE cache, ULONG flags)
{
    (void)low; (void)high; (void)skip; (void)cache; (void)flags;
    if (fault_hit(FAKE_FAULT_MDL_PAGES) || bytes == 0)
        return NULL;
    const SIZE_T rounded = (bytes + PAGE_SIZE - 1u) & ~(SIZE_T)(PAGE_SIZE - 1u);
    PVOID pages = aligned_alloc(PAGE_SIZE, rounded);
    if (!pages)
        fake_fatal("host out of memory for %zu MDL bytes", (size_t)bytes);
    memset(pages, 0xa5, rounded);
    PMDL mdl = mdl_describe(pages, rounded, 1);
    if (!mdl) {
        free(pages);
        return NULL;
    }
    ++mdl_live;
    return mdl;
}
PMDL MmAllocatePagesForMdl(PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high, PHYSICAL_ADDRESS skip,
                           SIZE_T bytes)
{
    return MmAllocatePagesForMdlEx(low, high, skip, bytes, MmCached, 0);
}
void MmFreePagesFromMdl(PMDL mdl)
{
    if (!mdl || !mdl->fake_buffer)
        fake_fatal("MmFreePagesFromMdl of an MDL without allocated pages");
    free(mdl->fake_buffer);
    mdl->fake_buffer = NULL;
    --mdl_live;
}
PVOID MmMapLockedPagesSpecifyCache(PMDL mdl, KPROCESSOR_MODE mode, MEMORY_CACHING_TYPE cache,
    PVOID requested, ULONG bug_check, ULONG priority)
{
    (void)mode; (void)cache; (void)requested; (void)bug_check; (void)priority;
    if (fault_hit(FAKE_FAULT_MAP_LOCKED))
        return NULL;
    mdl->MappedSystemVa = (PUCHAR)mdl->StartVa + mdl->ByteOffset;
    return mdl->MappedSystemVa;
}
PVOID fake_mdl_system_address(PMDL mdl, ULONG priority)
{
    return MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, 0, priority);
}
void MmUnmapLockedPages(PVOID address, PMDL mdl)
{
    if (!mdl || address != (PUCHAR)mdl->StartVa + mdl->ByteOffset)
        fake_fatal("MmUnmapLockedPages of an address the MDL did not map");
    mdl->MappedSystemVa = NULL;
}
PMDL IoAllocateMdl(PVOID address, ULONG length, BOOLEAN secondary, BOOLEAN charge, PVOID irp)
{
    (void)secondary; (void)charge; (void)irp;
    return mdl_describe(address, length, 0);
}
void IoFreeMdl(PMDL mdl) { ExFreePool(mdl); }
void MmProbeAndLockPages(PMDL mdl, KPROCESSOR_MODE mode, LOCK_OPERATION operation)
{
    (void)mdl; (void)mode; (void)operation;
}
void MmUnlockPages(PMDL mdl) { (void)mdl; }
PVOID MmMapIoSpace(PHYSICAL_ADDRESS address, SIZE_T bytes, MEMORY_CACHING_TYPE cache)
{
    (void)bytes; (void)cache;
    return (PVOID)(ULONG_PTR)address.QuadPart;
}
PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS address, SIZE_T bytes, ULONG protect)
{
    (void)protect;
    return MmMapIoSpace(address, bytes, MmNonCached);
}
void MmUnmapIoSpace(PVOID address, SIZE_T bytes) { (void)address; (void)bytes; }
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void)
{
    PPHYSICAL_MEMORY_RANGE ranges = ExAllocatePool2(POOL_FLAG_NON_PAGED, 2 * sizeof(*ranges),
                                                    'mPmM');
    if (ranges) {
        ranges[0].BaseAddress.QuadPart = 0;
        ranges[0].NumberOfBytes.QuadPart = 1ll << 47;
    }
    return ranges;
}

/* ---- Rtl ------------------------------------------------------------------ */
SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n)
{
    SIZE_T i = 0;
    while (i < n && ((const UCHAR *)a)[i] == ((const UCHAR *)b)[i])
        ++i;
    return i;
}
void RtlInitUnicodeString(PUNICODE_STRING string, PCWSTR source)
{
    SIZE_T length = 0;
    while (source && source[length])
        ++length;
    string->Buffer = (PWSTR)source;
    string->Length = (USHORT)(length * sizeof(WCHAR));
    string->MaximumLength = source ? (USHORT)(string->Length + sizeof(WCHAR)) : 0;
}
ULONG RtlWalkFrameChain(PVOID *callers, ULONG count, ULONG flags)
{
    (void)callers; (void)count; (void)flags;
    return 0;
}

/* ---- Security ------------------------------------------------------------ */
static SID local_system_sid = {1, 1, {0, 0, 0, 0, 0, 5}, {18}};
static SID admins_sid = {1, 1, {0, 0, 0, 0, 0, 5}, {544}};
static SE_EXPORTS se_exports = {{7, 0}, &local_system_sid, &admins_sid};
PSE_EXPORTS SeExports = &se_exports;
NTSTATUS RtlCreateAcl(PACL acl, ULONG length, ULONG revision)
{
    memset(acl, 0, sizeof(*acl));
    acl->AclRevision = (UCHAR)revision;
    acl->AclSize = (USHORT)length;
    return STATUS_SUCCESS;
}
NTSTATUS RtlCreateSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, ULONG revision)
{
    memset(descriptor, 0, sizeof(*descriptor));
    descriptor->Revision = (UCHAR)revision;
    return STATUS_SUCCESS;
}
NTSTATUS RtlSetDaclSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, BOOLEAN present,
                                      PACL dacl, BOOLEAN defaulted)
{
    (void)defaulted;
    descriptor->Dacl = present ? dacl : NULL;
    return STATUS_SUCCESS;
}
NTSTATUS RtlSetOwnerSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, PSID owner,
                                       BOOLEAN defaulted)
{
    (void)defaulted;
    descriptor->Owner = owner;
    return STATUS_SUCCESS;
}
NTSTATUS RtlGetDaclSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, PBOOLEAN present,
                                      PACL *dacl, PBOOLEAN defaulted)
{
    *present = descriptor->Dacl != NULL;
    *dacl = descriptor->Dacl;
    *defaulted = FALSE;
    return STATUS_SUCCESS;
}
NTSTATUS RtlGetOwnerSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, PSID *owner,
                                       PBOOLEAN defaulted)
{
    *owner = descriptor->Owner;
    *defaulted = FALSE;
    return STATUS_SUCCESS;
}
BOOLEAN RtlEqualSid(PSID a, PSID b)
{
    return a && b && a->SubAuthorityCount == b->SubAuthorityCount &&
        !memcmp(a->Authority, b->Authority, sizeof(a->Authority)) &&
        !memcmp(a->SubAuthority, b->SubAuthority, a->SubAuthorityCount * sizeof(ULONG));
}
static BOOLEAN privilege_granted = TRUE;
void fake_set_privilege_granted(BOOLEAN granted) { privilege_granted = granted; }

BOOLEAN SeSinglePrivilegeCheck(LUID privilege, KPROCESSOR_MODE mode)
{
    (void)privilege; (void)mode;
    if (irql != PASSIVE_LEVEL)
        fake_fatal("SeSinglePrivilegeCheck above PASSIVE_LEVEL");
    return privilege_granted;
}
NTSTATUS ZwQuerySecurityObject(HANDLE handle, SECURITY_INFORMATION information,
                               PSECURITY_DESCRIPTOR descriptor, ULONG length, PULONG needed)
{
    (void)handle; (void)information;
    *needed = sizeof(SECURITY_DESCRIPTOR);
    if (length < sizeof(SECURITY_DESCRIPTOR))
        return STATUS_BUFFER_TOO_SMALL;
    RtlCreateSecurityDescriptor(descriptor, SECURITY_DESCRIPTOR_REVISION);
    descriptor->Owner = &local_system_sid;
    return STATUS_SUCCESS;
}

/* ---- Locks ---------------------------------------------------------------- */
void KeInitializeSpinLock(PKSPIN_LOCK lock) { *lock = 0; }
void KeAcquireSpinLock(PKSPIN_LOCK lock, PKIRQL old)
{
    if (irql > DISPATCH_LEVEL)
        fake_fatal("KeAcquireSpinLock above DISPATCH_LEVEL");
    *old = irql;
    irql = DISPATCH_LEVEL;
    const ULONG_PTR owner = (ULONG_PTR)&irql;
    ULONG_PTR expected = 0;
    while (!__atomic_compare_exchange_n(lock, &expected, owner, FALSE,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        if (expected == owner)
            fake_fatal("spin lock %p acquired twice (deadlock)", (void *)lock);
        expected = 0;
    }
    ++locks_held;
}
void KeReleaseSpinLock(PKSPIN_LOCK lock, KIRQL old)
{
    if (__atomic_load_n(lock, __ATOMIC_RELAXED) != (ULONG_PTR)&irql)
        fake_fatal("spin lock %p released but not held", (void *)lock);
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
    irql = old;
    --locks_held;
}
void KeAcquireSpinLockAtDpcLevel(PKSPIN_LOCK lock)
{
    KIRQL old;
    if (irql < DISPATCH_LEVEL)
        fake_fatal("KeAcquireSpinLockAtDpcLevel below DISPATCH_LEVEL");
    KeAcquireSpinLock(lock, &old);
}
void KeReleaseSpinLockFromDpcLevel(PKSPIN_LOCK lock) { KeReleaseSpinLock(lock, DISPATCH_LEVEL); }
void ExInitializeFastMutex(PFAST_MUTEX mutex)
{
    memset(mutex, 0, sizeof(*mutex));
    mutex->fake_type = FAKE_FAST_MUTEX;
}
void ExAcquireFastMutex(PFAST_MUTEX mutex)
{
    if (mutex->fake_type != FAKE_FAST_MUTEX)
        fake_fatal("fast mutex %p used before ExInitializeFastMutex", (void *)mutex);
    if (mutex->owned)
        fake_fatal("fast mutex %p acquired twice (deadlock)", (void *)mutex);
    if (irql > APC_LEVEL)
        fake_fatal("ExAcquireFastMutex above APC_LEVEL");
    mutex->owned = 1;
    mutex->old_irql = irql;
    irql = APC_LEVEL;
    ++locks_held;
}
void ExReleaseFastMutex(PFAST_MUTEX mutex)
{
    if (!mutex->owned)
        fake_fatal("fast mutex %p released but not held", (void *)mutex);
    mutex->owned = 0;
    irql = mutex->old_irql;
    --locks_held;
}
void KeInitializeMutex(PKMUTEX mutex, ULONG level)
{
    (void)level;
    mutex->Header.fake_type = FAKE_MUTEX;
    mutex->Header.signal_state = 1;
}
LONG KeReleaseMutex(PKMUTEX mutex, BOOLEAN wait)
{
    (void)wait;
    if (mutex->Header.fake_type != FAKE_MUTEX || mutex->Header.signal_state)
        fake_fatal("kernel mutex %p released but not held", (void *)mutex);
    mutex->Header.signal_state = 1;
    --locks_held;
    return 0;
}

/* ---- Events, threads and waits ----------------------------------------- */
typedef struct fake_thread {
    FAKE_DISPATCHER_HEADER Header;
    PKSTART_ROUTINE start;
    PVOID context;
    int references;
    struct fake_thread *next;
} fake_thread;
static fake_thread *threads;
static unsigned thread_count;
static fake_thread *running_thread;
static jmp_buf *thread_exit;
static struct _FAKE_KOBJECT { int unused; } system_process, test_thread_object;
static struct _FAKE_OBJECT_TYPE { int unused; } thread_type;
static POBJECT_TYPE thread_type_pointer = &thread_type;
POBJECT_TYPE *PsThreadType = &thread_type_pointer;
PEPROCESS PsInitialSystemProcess = &system_process;
unsigned fake_system_threads(void) { return thread_count; }

void KeInitializeEvent(PKEVENT event, EVENT_TYPE type, BOOLEAN state)
{
    event->Header.fake_type = FAKE_EVENT;
    event->Header.signal_state = state;
    event->type = type;
}
LONG KeSetEvent(PKEVENT event, KPRIORITY increment, BOOLEAN wait)
{
    (void)increment; (void)wait;
    const LONG previous = event->Header.signal_state;
    event->Header.signal_state = 1;
    return previous;
}
void KeClearEvent(PKEVENT event) { event->Header.signal_state = 0; }
LONG KeResetEvent(PKEVENT event)
{
    const LONG previous = event->Header.signal_state;
    event->Header.signal_state = 0;
    return previous;
}

/* Run a recorded system thread to its end, as a wait on it would see it. */
static void thread_run(fake_thread *thread)
{
    jmp_buf exit_point, *outer = thread_exit;
    fake_thread *outer_thread = running_thread;
    const KIRQL saved = irql;
    if (thread->Header.signal_state)
        return;
    thread_exit = &exit_point;
    running_thread = thread;
    if (!setjmp(exit_point))
        thread->start(thread->context);
    thread_exit = outer;
    running_thread = outer_thread;
    irql = saved;
    thread->Header.signal_state = 1;
}

NTSTATUS KeWaitForSingleObject(PVOID object, KWAIT_REASON reason, KPROCESSOR_MODE mode,
                               BOOLEAN alertable, PLARGE_INTEGER timeout)
{
    FAKE_DISPATCHER_HEADER *header = object;
    (void)reason; (void)mode; (void)alertable;
    if (irql > APC_LEVEL && !(timeout && timeout->QuadPart == 0))
        fake_fatal("KeWaitForSingleObject at IRQL %u", irql);
    switch (header->fake_type) {
    case FAKE_THREAD:
        thread_run((fake_thread *)header);
        return STATUS_SUCCESS;
    case FAKE_MUTEX:
        if (header->signal_state) {
            header->signal_state = 0;
            ++locks_held;
            return STATUS_SUCCESS;
        }
        break;
    case FAKE_EVENT:
        if (header->signal_state) {
            if (((PKEVENT)object)->type == SynchronizationEvent)
                header->signal_state = 0;
            return STATUS_SUCCESS;
        }
        break;
    default:
        fake_fatal("wait on an object the fake does not know (%p)", object);
    }
    if (!timeout)
        fake_fatal("wait on %p can never be satisfied on one thread", object);
    if (timeout->QuadPart < 0)
        clock_100ns += (ULONGLONG)-timeout->QuadPart;
    return STATUS_TIMEOUT;
}
NTSTATUS ZwWaitForSingleObject(HANDLE handle, BOOLEAN alertable, PLARGE_INTEGER timeout)
{
    return KeWaitForSingleObject(handle, Executive, KernelMode, alertable, timeout);
}

NTSTATUS PsCreateSystemThread(PHANDLE handle, ULONG access, POBJECT_ATTRIBUTES attributes,
                              HANDLE process, PCLIENT_ID client, PKSTART_ROUTINE start,
                              PVOID context)
{
    (void)access; (void)attributes; (void)process; (void)client;
    if (fault_hit(FAKE_FAULT_THREAD))
        return STATUS_INSUFFICIENT_RESOURCES;
    fake_thread *thread = calloc(1, sizeof(*thread));
    if (!thread)
        fake_fatal("host out of memory for a thread");
    thread->Header.fake_type = FAKE_THREAD;
    thread->start = start;
    thread->context = context;
    thread->references = 1;
    thread->next = threads;
    threads = thread;
    ++thread_count;
    *handle = thread;
    return STATUS_SUCCESS;
}
NTSTATUS PsTerminateSystemThread(NTSTATUS status)
{
    (void)status;
    if (!thread_exit)
        fake_fatal("PsTerminateSystemThread outside a system thread");
    longjmp(*thread_exit, 1);
}
PEPROCESS PsGetCurrentProcess(void) { return &system_process; }
HANDLE PsGetCurrentProcessId(void) { return (HANDLE)(ULONG_PTR)4; }
PETHREAD PsGetCurrentThread(void)
{
    return running_thread ? (PETHREAD)running_thread : &test_thread_object;
}
HANDLE PsGetCurrentThreadId(void) { return (HANDLE)(ULONG_PTR)(running_thread ? 8 : 12); }
HANDLE PsGetProcessId(PEPROCESS process) { (void)process; return (HANDLE)(ULONG_PTR)4; }
BOOLEAN PsIsSystemThread(PETHREAD thread) { (void)thread; return TRUE; }
KPROCESSOR_MODE ExGetPreviousMode(void) { return KernelMode; }
NTSTATUS ObReferenceObjectByHandle(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type,
                                   KPROCESSOR_MODE mode, PVOID *object, PVOID information)
{
    (void)access; (void)type; (void)mode; (void)information;
    FAKE_DISPATCHER_HEADER *header = handle;
    if (!header || header->fake_type != FAKE_THREAD)
        return STATUS_INVALID_HANDLE;
    ++((fake_thread *)header)->references;
    *object = handle;
    return STATUS_SUCCESS;
}
void fake_ob_reference(PVOID object)
{
    FAKE_DISPATCHER_HEADER *header = object;
    if (header && header->fake_type == FAKE_THREAD)
        ++((fake_thread *)header)->references;
}
void fake_ob_dereference(PVOID object)
{
    FAKE_DISPATCHER_HEADER *header = object;
    if (header && header->fake_type == FAKE_THREAD &&
        --((fake_thread *)header)->references < 0)
        fake_fatal("thread object %p dereferenced too often", object);
}

/* ---- Rundown protection ---------------------------------------------- */
#define RUNDOWN_ACTIVE ((LONG_PTR)1 << 40)
void ExInitializeRundownProtection(PEX_RUNDOWN_REF ref) { ref->count = 0; }
BOOLEAN ExAcquireRundownProtection(PEX_RUNDOWN_REF ref)
{
    if (ref->count & RUNDOWN_ACTIVE)
        return FALSE;
    ++ref->count;
    return TRUE;
}
void ExReleaseRundownProtection(PEX_RUNDOWN_REF ref)
{
    if ((ref->count & ~RUNDOWN_ACTIVE) == 0)
        fake_fatal("rundown protection released but not held");
    --ref->count;
}
void ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF ref)
{
    if (ref->count & ~RUNDOWN_ACTIVE)
        fake_fatal("rundown wait with %ld references held",
                   (long)(ref->count & ~RUNDOWN_ACTIVE));
    ref->count = RUNDOWN_ACTIVE;
}

/* ---- DPCs, timers, work items ------------------------------------------ */
#define DEFERRED_MAX 256
static PKDPC dpc_queue[DEFERRED_MAX];
static unsigned dpc_count;
void KeInitializeDpc(PRKDPC dpc, PKDEFERRED_ROUTINE routine, PVOID context)
{
    memset(dpc, 0, sizeof(*dpc));
    dpc->DeferredRoutine = routine;
    dpc->DeferredContext = context;
}
BOOLEAN KeInsertQueueDpc(PRKDPC dpc, PVOID argument1, PVOID argument2)
{
    if (dpc->queued)
        return FALSE;
    if (dpc_count == DEFERRED_MAX)
        fake_fatal("more than %d DPCs queued", DEFERRED_MAX);
    dpc->queued = 1;
    dpc->SystemArgument1 = argument1;
    dpc->SystemArgument2 = argument2;
    dpc_queue[dpc_count++] = dpc;
    return TRUE;
}
BOOLEAN KeRemoveQueueDpc(PRKDPC dpc)
{
    for (unsigned i = 0; i < dpc_count; ++i)
        if (dpc_queue[i] == dpc) {
            memmove(dpc_queue + i, dpc_queue + i + 1, (dpc_count - i - 1) * sizeof(*dpc_queue));
            --dpc_count;
            dpc->queued = 0;
            return TRUE;
        }
    return FALSE;
}
void KeSetImportanceDpc(PRKDPC dpc, KDPC_IMPORTANCE importance) { dpc->importance = (UCHAR)importance; }
NTSTATUS KeSetTargetProcessorDpcEx(PKDPC dpc, PPROCESSOR_NUMBER processor)
{
    dpc->target = *processor;
    return STATUS_SUCCESS;
}
unsigned fake_run_dpcs(void)
{
    unsigned ran = 0;
    while (dpc_count) {
        PKDPC dpc = dpc_queue[0];
        memmove(dpc_queue, dpc_queue + 1, --dpc_count * sizeof(*dpc_queue));
        dpc->queued = 0;
        const KIRQL saved = irql;
        irql = DISPATCH_LEVEL;
        dpc->DeferredRoutine(dpc, dpc->DeferredContext, dpc->SystemArgument1,
                             dpc->SystemArgument2);
        irql = saved;
        ++ran;
    }
    return ran;
}
void KeFlushQueuedDpcs(void) { (void)fake_run_dpcs(); }

struct _EX_TIMER {
    PEXT_CALLBACK callback;
    PVOID context;
    ULONGLONG due, period;
    int armed;
    struct _EX_TIMER *next;
};
static struct _EX_TIMER *timers;
PEX_TIMER ExAllocateTimer(PEXT_CALLBACK callback, PVOID context, ULONG attributes)
{
    (void)attributes;
    if (fault_hit(FAKE_FAULT_TIMER))
        return NULL;
    PEX_TIMER timer = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*timer), 'mTxE');
    if (!timer)
        return NULL;
    timer->callback = callback;
    timer->context = context;
    timer->next = timers;
    timers = timer;
    return timer;
}
BOOLEAN ExSetTimer(PEX_TIMER timer, LONGLONG due, LONGLONG period, PEXT_SET_PARAMETERS parameters)
{
    (void)parameters;
    const BOOLEAN was = (BOOLEAN)timer->armed;
    timer->due = due < 0 ? clock_100ns + (ULONGLONG)-due : (ULONGLONG)due;
    timer->period = period > 0 ? (ULONGLONG)period : 0;
    timer->armed = 1;
    return was;
}
BOOLEAN ExCancelTimer(PEX_TIMER timer, PEXT_CANCEL_PARAMETERS parameters)
{
    (void)parameters;
    const BOOLEAN was = (BOOLEAN)timer->armed;
    timer->armed = 0;
    return was;
}
BOOLEAN ExDeleteTimer(PEX_TIMER timer, BOOLEAN cancel, BOOLEAN wait, PEXT_DELETE_PARAMETERS parameters)
{
    (void)cancel; (void)wait; (void)parameters;
    const BOOLEAN was = (BOOLEAN)timer->armed;
    for (PEX_TIMER *link = &timers; *link; link = &(*link)->next)
        if (*link == timer) {
            *link = timer->next;
            ExFreePool(timer);
            return was;
        }
    fake_fatal("ExDeleteTimer of an unknown timer");
}
unsigned fake_fire_timers(void)
{
    unsigned fired = 0;
    for (PEX_TIMER timer = timers; timer; timer = timer->next) {
        if (!timer->armed || timer->due > clock_100ns)
            continue;
        if (timer->period)
            timer->due += timer->period;
        else
            timer->armed = 0;
        const KIRQL saved = irql;
        irql = DISPATCH_LEVEL;
        timer->callback(timer, timer->context);
        irql = saved;
        ++fired;
    }
    return fired;
}

struct _IO_WORKITEM {
    PIO_WORKITEM_ROUTINE routine;
    PVOID context;
    PDEVICE_OBJECT device;
    int queued;
};
static PIO_WORKITEM work_queue[DEFERRED_MAX];
static unsigned work_count;
PIO_WORKITEM IoAllocateWorkItem(PDEVICE_OBJECT device)
{
    if (fault_hit(FAKE_FAULT_WORK_ITEM))
        return NULL;
    PIO_WORKITEM item = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*item), 'kWoI');
    if (item)
        item->device = device;
    return item;
}
void IoFreeWorkItem(PIO_WORKITEM item)
{
    if (item->queued)
        fake_fatal("IoFreeWorkItem of a queued work item");
    ExFreePool(item);
}
void IoQueueWorkItem(PIO_WORKITEM item, PIO_WORKITEM_ROUTINE routine, WORK_QUEUE_TYPE queue,
                     PVOID context)
{
    (void)queue;
    if (item->queued)
        fake_fatal("work item queued twice");
    if (work_count == DEFERRED_MAX)
        fake_fatal("more than %d work items queued", DEFERRED_MAX);
    item->routine = routine;
    item->context = context;
    item->queued = 1;
    work_queue[work_count++] = item;
}
unsigned fake_run_work_items(void)
{
    unsigned ran = 0;
    while (work_count) {
        PIO_WORKITEM item = work_queue[0];
        memmove(work_queue, work_queue + 1, --work_count * sizeof(*work_queue));
        item->queued = 0;
        const KIRQL saved = irql;
        irql = PASSIVE_LEVEL;
        item->routine(item->device, item->context);
        irql = saved;
        ++ran;
    }
    return ran;
}

/* ---- Registry ------------------------------------------------------------- */
typedef struct fake_key { ULONG fake_type; } fake_key;
static fake_key the_key = {FAKE_KEY};
static unsigned key_handles;
unsigned fake_registry_open_handles(void) { return key_handles; }
typedef struct registry_value {
    char name[96];
    ULONG type, size;
    unsigned long writes;
    UCHAR *data;
} registry_value;
static registry_value *registry;
static size_t registry_count, registry_capacity;
static unsigned long registry_writes;
unsigned long fake_registry_writes(void) { return registry_writes; }

static void ascii_name(const UNICODE_STRING *name, char *out, size_t capacity)
{
    size_t i, n = name->Length / sizeof(WCHAR);
    for (i = 0; i < n && i + 1 < capacity; ++i)
        out[i] = name->Buffer[i] < 0x80 ? (char)name->Buffer[i] : '?';
    out[i] = 0;
}
static registry_value *registry_find(const char *name)
{
    for (size_t i = 0; i < registry_count; ++i)
        if (!strcmp(registry[i].name, name))
            return &registry[i];
    return NULL;
}
unsigned long fake_registry_value_writes(const char *name)
{
    const registry_value *value = registry_find(name);
    return value ? value->writes : 0;
}
static registry_value *registry_store(const char *name, ULONG type, const void *data, ULONG size)
{
    registry_value *value = registry_find(name);
    if (!value) {
        if (registry_count == registry_capacity) {
            registry_capacity = registry_capacity ? 2 * registry_capacity : 64;
            registry = realloc(registry, registry_capacity * sizeof(*registry));
            if (!registry)
                fake_fatal("host out of memory for the registry");
        }
        value = &registry[registry_count++];
        memset(value, 0, sizeof(*value));
        snprintf(value->name, sizeof(value->name), "%s", name);
    }
    if (value->size != size || !value->data) {
        free(value->data);
        value->data = malloc(size ? size : 1);
        if (!value->data)
            fake_fatal("host out of memory for a registry value");
    }
    memcpy(value->data, data, size);
    value->type = type;
    value->size = size;
    return value;
}
void fake_registry_seed(const char *name, ULONG type, const void *data, ULONG size)
{
    registry_store(name, type, data, size);
}
int fake_registry_value(const char *name, ULONG *type, void *data, ULONG capacity, ULONG *size)
{
    const registry_value *value = registry_find(name);
    if (!value)
        return -1;
    if (type)
        *type = value->type;
    if (size)
        *size = value->size;
    if (data)
        memcpy(data, value->data, value->size < capacity ? value->size : capacity);
    return 0;
}
static NTSTATUS key_open(PHANDLE key)
{
    if (fault_hit(FAKE_FAULT_REGISTRY_OPEN))
        return STATUS_ACCESS_DENIED;
    ++key_handles;
    *key = &the_key;
    return STATUS_SUCCESS;
}
NTSTATUS ZwOpenKey(PHANDLE key, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    (void)access; (void)attributes;
    return key_open(key);
}
NTSTATUS ZwOpenKeyEx(PHANDLE key, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG options)
{
    (void)options;
    return ZwOpenKey(key, access, attributes);
}
NTSTATUS ZwCreateKey(PHANDLE key, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG index,
                     PUNICODE_STRING class_name, ULONG options, PULONG disposition)
{
    (void)index; (void)class_name; (void)options;
    if (disposition)
        *disposition = 2;
    return ZwOpenKey(key, access, attributes);
}
void ProbeForRead(volatile VOID *address, SIZE_T bytes, ULONG alignment)
{
    ULONG_PTR start = (ULONG_PTR)address;
    if (bytes && (!start || start % alignment || start > (ULONG_PTR)MM_HIGHEST_USER_ADDRESS ||
                  bytes - 1 > (ULONG_PTR)MM_HIGHEST_USER_ADDRESS - start))
        fake_fatal("invalid host user buffer");
}

void ProbeForWrite(volatile VOID *address, SIZE_T bytes, ULONG alignment)
{
    ProbeForRead(address, bytes, alignment);
}

NTSTATUS ZwFlushKey(HANDLE key)
{
    if (key != &the_key)
        fake_fatal("ZwFlushKey on a handle that is not an open key");
    if (irql != PASSIVE_LEVEL)
        fake_fatal("ZwFlushKey above PASSIVE_LEVEL");
    return STATUS_SUCCESS;
}

NTSTATUS ZwSetValueKey(HANDLE key, PUNICODE_STRING name, ULONG index, ULONG type, PVOID data,
                       ULONG size)
{
    char ascii[96];
    (void)index;
    if (key != &the_key)
        fake_fatal("ZwSetValueKey on a handle that is not an open key");
    if (irql != PASSIVE_LEVEL)
        fake_fatal("ZwSetValueKey above PASSIVE_LEVEL");
    if (fault_hit(FAKE_FAULT_REGISTRY_SET))
        return STATUS_ACCESS_DENIED;
    ascii_name(name, ascii, sizeof(ascii));
    ++registry_store(ascii, type, data, size)->writes;
    ++registry_writes;
    return STATUS_SUCCESS;
}
NTSTATUS ZwQueryValueKey(HANDLE key, PUNICODE_STRING name, KEY_VALUE_INFORMATION_CLASS kind,
                         PVOID information, ULONG length, PULONG result_length)
{
    char ascii[96];
    if (key != &the_key)
        fake_fatal("ZwQueryValueKey on a handle that is not an open key");
    if (kind != KeyValuePartialInformation)
        return STATUS_NOT_SUPPORTED;
    ascii_name(name, ascii, sizeof(ascii));
    const registry_value *value = registry_find(ascii);
    if (!value)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    const ULONG needed = (ULONG)offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + value->size;
    *result_length = needed;
    if (length < needed)
        return STATUS_BUFFER_TOO_SMALL;
    PKEY_VALUE_PARTIAL_INFORMATION out = information;
    out->TitleIndex = 0;
    out->Type = value->type;
    out->DataLength = value->size;
    memcpy(out->Data, value->data, value->size);
    return STATUS_SUCCESS;
}
NTSTATUS ZwDeleteValueKey(HANDLE key, PUNICODE_STRING name)
{
    char ascii[96];
    (void)key;
    ascii_name(name, ascii, sizeof(ascii));
    registry_value *value = registry_find(ascii);
    if (!value)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    free(value->data);
    *value = registry[--registry_count];
    return STATUS_SUCCESS;
}
NTSTATUS ZwClose(HANDLE handle)
{
    FAKE_DISPATCHER_HEADER *header = handle;
    if (handle == &the_key) {
        if (!key_handles)
            fake_fatal("ZwClose without an open registry key");
        --key_handles;
        return STATUS_SUCCESS;
    }
    if (header && header->fake_type == FAKE_THREAD) {
        fake_ob_dereference(handle);
        return STATUS_SUCCESS;
    }
    fake_fatal("ZwClose of an unknown handle %p", handle);
}
NTSTATUS IoGetDevicePropertyData(PDEVICE_OBJECT device, const DEVPROPKEY *key, LCID lcid,
                                 ULONG flags, ULONG size, PVOID data, PULONG required,
                                 PDEVPROPTYPE type)
{
    (void)device; (void)key; (void)lcid; (void)flags; (void)size; (void)data; (void)type;
    if (required)
        *required = 0;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* ---- Ports ---------------------------------------------------------------- */
void WRITE_PORT_UCHAR(PUCHAR port, UCHAR value) { (void)port; (void)value; }
void WRITE_PORT_USHORT(PUSHORT port, USHORT value) { (void)port; (void)value; }
void WRITE_PORT_ULONG(PULONG port, ULONG value) { (void)port; (void)value; }
UCHAR READ_PORT_UCHAR(PUCHAR port) { (void)port; return 0; }
USHORT READ_PORT_USHORT(PUSHORT port) { (void)port; return 0; }
ULONG READ_PORT_ULONG(PULONG port) { (void)port; return 0; }

/* ---- The RM transport --------------------------------------------------- */
/* The vGPU host's RPC registers (NVIDIA GSP-style rings on BAR0). The send
 * page keeps the retained message descriptor at +0/+4 and the ring's put and
 * get at +8/+12; the receive page keeps put/get at +8/+12. These constants
 * are the device's, written down here independently of include/osvgpu so
 * that a change on the driver side shows up as a protocol failure. */
#define RM_BAR0_RPC 0x0008f000u
#define RM_DOORBELL 0x50u
#define RM_RING_BYTES 4096u
#define RM_RING_ENTRY 8u
#define RM_DESC_VALID 0x8u
#define RM_HEADER_RESULT 16u
#define RM_HEADER_SEQUENCE 24u
#define RM_RESULT_PENDING 0xffffffffu
static fake_rm_device *rm_device;
static fake_rm_handler rm_handler;
static void *rm_context;
static unsigned long rm_requests, rm_doorbells;
unsigned long fake_rm_requests(void) { return rm_requests; }
unsigned long fake_rm_doorbells(void) { return rm_doorbells; }

static ULONG ring_word(PVOID page, ULONG offset) { return *(volatile ULONG *)((PUCHAR)page + offset); }
static void ring_store(PVOID page, ULONG offset, ULONG value)
{
    *(volatile ULONG *)((PUCHAR)page + offset) = value;
}

void fake_rm_attach(fake_rm_device *device, fake_rm_handler handler, void *context)
{
    memset(device, 0, sizeof(*device));
    device->bar0_bytes = RM_BAR0_RPC + PAGE_SIZE;
    device->bar0 = contiguous_alloc(device->bar0_bytes);
    device->send_page = contiguous_alloc(PAGE_SIZE);
    device->recv_page = contiguous_alloc(PAGE_SIZE);
    device->message_page = contiguous_alloc(PAGE_SIZE);
    rm_device = device;
    rm_handler = handler;
    rm_context = context;
}
void fake_rm_detach(fake_rm_device *device)
{
    if (rm_device == device)
        rm_device = NULL;
    MmFreeContiguousMemory(device->bar0);
    MmFreeContiguousMemory(device->send_page);
    MmFreeContiguousMemory(device->recv_page);
    MmFreeContiguousMemory(device->message_page);
    memset(device, 0, sizeof(*device));
}

static void rm_doorbell(void)
{
    fake_rm_device *device = rm_device;
    const ULONG put = ring_word(device->send_page, 8), get = ring_word(device->send_page, 12);
    ++rm_doorbells;
    if (put == get)
        return;
    const ULONG lo = ring_word(device->send_page, 0), hi = ring_word(device->send_page, 4);
    if (!(lo & RM_DESC_VALID))
        fake_fatal("doorbell with an invalid message descriptor %08x:%08x", hi, lo);
    const ULONGLONG pfn = ((ULONGLONG)hi << 20) | (lo >> 12);
    uint8_t *message = (uint8_t *)(ULONG_PTR)(pfn << PAGE_SHIFT);
    fake_rm_request request = {
        .function = *(ULONG *)(message + 12),
        .length = *(ULONG *)(message + 8),
        .sequence = *(ULONG *)(message + RM_HEADER_SEQUENCE),
        .message = message,
    };
    ULONG result = 0;
    ++rm_requests;
    const fake_rm_action action = rm_handler ? rm_handler(rm_context, &request, &result)
                                             : FAKE_RM_REPLY;
    if (action == FAKE_RM_NOT_CONSUMED)
        return;
    ring_store(device->send_page, 12, put);
    if (action == FAKE_RM_NO_REPLY)
        return;
    if (action == FAKE_RM_BAD_HEADER)
        *(ULONG *)(message + RM_HEADER_SEQUENCE) = request.sequence + 1u;
    *(volatile ULONG *)(message + RM_HEADER_RESULT) = result;
    if (result == RM_RESULT_PENDING)
        fake_fatal("RM handler returned the pending sentinel as a result");
    if (action == FAKE_RM_NO_RING_POST)
        return;
    ring_store(device->recv_page, 8,
               (ring_word(device->recv_page, 8) + RM_RING_ENTRY) % RM_RING_BYTES);
}

void WRITE_REGISTER_ULONG(volatile ULONG *reg, ULONG value)
{
    *reg = value;
    if (rm_device && (PUCHAR)reg == rm_device->bar0 + RM_BAR0_RPC + RM_DOORBELL)
        rm_doorbell();
}
ULONG READ_REGISTER_ULONG(volatile ULONG *reg) { return *reg; }

/* ---- DXGK callbacks ---------------------------------------------------- */
static fake_dxgk_counts dxgk_counts;
static DRIVER_INITIALIZATION_DATA initialization;
static int initialized;
const fake_dxgk_counts *fake_dxgk(void) { return &dxgk_counts; }
const DRIVER_INITIALIZATION_DATA *fake_dxgk_initialization(void)
{
    return initialized ? &initialization : NULL;
}
NTSTATUS DxgkInitialize(PDRIVER_OBJECT driver, PUNICODE_STRING registry_path,
                        DRIVER_INITIALIZATION_DATA *data)
{
    (void)driver; (void)registry_path;
    initialization = *data;
    initialized = 1;
    return STATUS_SUCCESS;
}
static DEVICE_OBJECT fake_pdo;
static NTSTATUS APIENTRY cb_get_device_information(HANDLE device, PDXGK_DEVICE_INFO info)
{
    (void)device;
    memset(info, 0, sizeof(*info));
    info->PhysicalDeviceObject = &fake_pdo;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY cb_read_device_space(HANDLE device, ULONG space, PVOID buffer,
                                              ULONG offset, ULONG length, PULONG read)
{
    (void)device; (void)space; (void)offset;
    memset(buffer, 0, length);
    *read = length;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY cb_synchronize(HANDLE device, PKSYNCHRONIZE_ROUTINE routine, PVOID context,
                                        ULONG message, PBOOLEAN result)
{
    (void)device; (void)message;
    const KIRQL saved = irql;
    ++dxgk_counts.synchronize;
    irql = DISPATCH_LEVEL + 3; /* device IRQL */
    const BOOLEAN value = routine(context);
    irql = saved;
    if (result)
        *result = value;
    return STATUS_SUCCESS;
}
static BOOLEAN APIENTRY cb_queue_dpc(HANDLE device) { (void)device; ++dxgk_counts.queue_dpc; return TRUE; }
static void APIENTRY cb_notify_interrupt(HANDLE device, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    (void)device;
    ++dxgk_counts.notify_interrupt;
    dxgk_counts.last_interrupt = *data;
}
static void APIENTRY cb_notify_dpc(HANDLE device) { (void)device; ++dxgk_counts.notify_dpc; }
static NTSTATUS APIENTRY cb_query_vidpn(D3DKMDT_HVIDPN vidpn, DXGK_VIDPN_INTERFACE_VERSION version,
                                        const DXGK_VIDPN_INTERFACE **interface)
{
    (void)vidpn; (void)version;
    *interface = NULL;
    return STATUS_NOT_SUPPORTED;
}
static void APIENTRY cb_log_etw(const GUID *guid, UCHAR type, USHORT bytes, PVOID buffer)
{
    (void)guid; (void)type; (void)bytes; (void)buffer;
    ++dxgk_counts.etw_events;
}
static PVOID APIENTRY cb_acquire_handle(const DXGKARGCB_GETHANDLEDATA *data,
                                       PDXGKARG_RELEASE_HANDLE release)
{
    (void)data;
    ++dxgk_counts.acquire_handle;
    *release = NULL;
    return NULL;
}
static void APIENTRY cb_release_handle(DXGKARGCB_RELEASEHANDLEDATA data)
{
    (void)data;
    ++dxgk_counts.release_handle;
}
static NTSTATUS APIENTRY cb_post_display(HANDLE device, PDXGK_DISPLAY_INFORMATION info)
{
    (void)device;
    memset(info, 0, sizeof(*info));
    return STATUS_NOT_SUPPORTED;
}
void fake_dxgkrnl_interface(DXGKRNL_INTERFACE *dxgk)
{
    memset(dxgk, 0, sizeof(*dxgk));
    dxgk->Size = sizeof(*dxgk);
    dxgk->Version = DXGKDDI_INTERFACE_VERSION;
    dxgk->DeviceHandle = &fake_pdo;
    dxgk->DxgkCbGetDeviceInformation = cb_get_device_information;
    dxgk->DxgkCbQueueDpc = cb_queue_dpc;
    dxgk->DxgkCbReadDeviceSpace = cb_read_device_space;
    dxgk->DxgkCbSynchronizeExecution = cb_synchronize;
    dxgk->DxgkCbNotifyInterrupt = cb_notify_interrupt;
    dxgk->DxgkCbNotifyDpc = cb_notify_dpc;
    dxgk->DxgkCbQueryVidPnInterface = cb_query_vidpn;
    dxgk->DxgkCbLogEtwEvent = cb_log_etw;
    dxgk->DxgkCbAcquireHandleData = cb_acquire_handle;
    dxgk->DxgkCbReleaseHandleData = cb_release_handle;
    dxgk->DxgkCbAcquirePostDisplayOwnership = cb_post_display;
}

/* ---- Reset ---------------------------------------------------------------- */
void fake_reset(void)
{
    while (pool_list.next != &pool_list)
        ExFreePool(pool_list.next + 1);
    timers = NULL; /* timers are pool blocks, freed above */
    for (size_t i = 0; i < registry_count; ++i)
        free(registry[i].data);
    registry_count = 0;
    key_handles = 0;
    registry_writes = 0;
    while (threads) {
        fake_thread *next = threads->next;
        free(threads);
        threads = next;
    }
    thread_count = 0;
    running_thread = NULL;
    thread_exit = NULL;
    memset(faults, 0, sizeof(faults));
    memset(&dxgk_counts, 0, sizeof(dxgk_counts));
    memset(&initialization, 0, sizeof(initialization));
    initialized = 0;
    dpc_count = work_count = 0;
    rm_device = NULL;
    rm_handler = NULL;
    rm_requests = rm_doorbells = 0;
    irql = PASSIVE_LEVEL;
    locks_held = critical_regions = 0;
    privilege_granted = TRUE;
    clock_100ns = 0;
    delay_hook = NULL;
    physical_override_address = NULL;
}
