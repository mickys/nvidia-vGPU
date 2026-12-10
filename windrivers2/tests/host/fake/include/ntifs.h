/* SPDX-License-Identifier: MIT */
/* Fake <ntifs.h> for host tests (card PT-37). Not the WDK: it declares only
 * what the miniport sources use, with the same names, so that src/kmd/wddm.c
 * compiles unmodified for the host. Kernel services are implemented by the
 * fake stub library tests/host/fake/fakewdk.c; tests control it through
 * tests/host/fake/fakewdk.h. See tests/host/README.md. */
#ifndef OSVGPU_FAKE_NTIFS_H
#define OSVGPU_FAKE_NTIFS_H

#if defined(_WIN32) || defined(_MSC_VER)
#error "the fake WDK is for host test builds only"
#endif

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ---- Compiler and annotation shims ------------------------------------ */
#define APIENTRY
#define NTAPI
#define FASTCALL
#define NTKERNELAPI
#define IN
#define OUT
#define OPTIONAL
#define CONST const
#define UNALIGNED
#define __forceinline inline __attribute__((always_inline))
#define DECLSPEC_ALIGN(x) __attribute__((aligned(x)))
#define _ReturnAddress() __builtin_return_address(0)
#define _Inout_updates_bytes_(n)
#define _In_
#define _Out_
#define _Inout_
#define C_ASSERT(e) _Static_assert(e, #e)
#define UNREFERENCED_PARAMETER(p) ((void)(p))
#define NOTHING
#define FIELD_OFFSET(type, field) ((LONG)offsetof(type, field))
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define ARRAYSIZE(a) RTL_NUMBER_OF(a)
#define CONTAINING_RECORD(address, type, field) \
    ((type *)((char *)(address) - offsetof(type, field)))
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif

/* Structured exception handling. The host has none: the guarded block always
 * runs and the handler never does. Probe faults are not modelled (README). */
#define EXCEPTION_EXECUTE_HANDLER 1
#define __try if (1)
#define __except(filter) else if (0 && (filter))
#define __finally
#define GetExceptionCode() ((NTSTATUS)0)

/* ---- Base types --------------------------------------------------------- */
typedef void VOID, *PVOID, **PPVOID;
typedef const void *PCVOID;
typedef char CHAR, *PCHAR;
typedef const char *PCSTR;
typedef uint8_t UCHAR, *PUCHAR, BOOLEAN, *PBOOLEAN, BYTE;
typedef int16_t SHORT;
typedef uint16_t USHORT, *PUSHORT, WORD;
/* WCHAR is UTF-16 as on Windows: host tests build with -fshort-wchar so that
 * L"" literals and the driver's WCHAR arrays keep their Windows sizes. */
_Static_assert(sizeof(L'x') == 2, "build host tests with -fshort-wchar");
typedef unsigned short WCHAR, *PWCHAR, *PWSTR, *PWCH;
typedef const unsigned short *PCWSTR;
/* glibc's wcscmp uses 32-bit wchar_t even for -fshort-wchar callers. */
static inline int fake_wcscmp(PCWSTR left, PCWSTR right)
{
    while (*left && *left == *right) { ++left; ++right; }
    return (int)*left - (int)*right;
}
#define wcscmp fake_wcscmp
typedef int32_t LONG, *PLONG, INT, NTSTATUS, *PNTSTATUS;
typedef uint32_t ULONG, *PULONG, UINT, *PUINT, DWORD, UINT32, ULONG32;
typedef int64_t LONGLONG, LONG64, *PLONG64, INT64;
typedef uint64_t ULONGLONG, ULONG64, *PULONG64, *PULONGLONG, UINT64, DWORD64;
typedef uintptr_t ULONG_PTR, SIZE_T, *PSIZE_T, *PULONG_PTR, UINT_PTR;
typedef intptr_t LONG_PTR, INT_PTR;
typedef void *HANDLE, **PHANDLE;
typedef ULONG ACCESS_MASK;
typedef UCHAR KIRQL, *PKIRQL;
typedef ULONG_PTR KSPIN_LOCK, *PKSPIN_LOCK;
typedef ULONG_PTR PFN_NUMBER, *PPFN_NUMBER;
typedef LONG KPRIORITY;
typedef ULONG LOGICAL;
typedef ULONG SECURITY_INFORMATION;
typedef ULONG DEVPROPTYPE, *PDEVPROPTYPE;
typedef ULONG LCID;
typedef const HANDLE IN_CONST_HANDLE;
typedef const void *IN_CONST_PVOID;
typedef void *IN_PVOID;
typedef ULONG IN_ULONG;
typedef UCHAR IN_UCHAR;
typedef BOOLEAN IN_BOOLEAN;
typedef ULONG *OUT_PULONG;

#define TRUE 1
#define FALSE 0
#define MAXULONG 0xffffffffu
#define MAXLONG 0x7fffffff
#define MAXUSHORT 0xffffu
#define MAXULONGLONG 0xffffffffffffffffull
#define MAXLONGLONG 0x7fffffffffffffffll
#define MAXULONG_PTR UINTPTR_MAX
#define PAGE_SIZE 0x1000u
#define PAGE_SHIFT 12
#define LOCALE_NEUTRAL 0

typedef union _LARGE_INTEGER {
    struct { ULONG LowPart; LONG HighPart; };
    struct { ULONG LowPart; LONG HighPart; } u;
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER, PHYSICAL_ADDRESS, *PPHYSICAL_ADDRESS;
typedef union _ULARGE_INTEGER {
    struct { ULONG LowPart; ULONG HighPart; };
    ULONGLONG QuadPart;
} ULARGE_INTEGER;
typedef struct _LUID { ULONG LowPart; LONG HighPart; } LUID, *PLUID;
typedef struct _GUID {
    ULONG Data1;
    USHORT Data2, Data3;
    UCHAR Data4[8];
} GUID, *LPGUID;
typedef const GUID *LPCGUID, *REFGUID;
typedef struct _UNICODE_STRING {
    USHORT Length, MaximumLength;
    PWSTR Buffer;
} UNICODE_STRING, *PUNICODE_STRING;
typedef const UNICODE_STRING *PCUNICODE_STRING;
typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY *Flink, *Blink;
} LIST_ENTRY, *PLIST_ENTRY;
typedef struct tagRECT { LONG left, top, right, bottom; } RECT, *PRECT;
typedef struct tagPOINT { LONG x, y; } POINT;
typedef struct _DEVPROPKEY { GUID fmtid; ULONG pid; } DEVPROPKEY;
#define DEVPROP_TYPE_STRING 0x12u
typedef struct _PROCESSOR_NUMBER { USHORT Group; UCHAR Number, Reserved; }
    PROCESSOR_NUMBER, *PPROCESSOR_NUMBER;
#define ALL_PROCESSOR_GROUPS 0xffffu

/* ---- Status codes (the values Windows uses) ------------------------------- */
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_TIMEOUT ((NTSTATUS)0x00000102L)
#define STATUS_PENDING ((NTSTATUS)0x00000103L)
#define STATUS_ALERTED ((NTSTATUS)0x00000101L)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002L)
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_NO_SUCH_DEVICE ((NTSTATUS)0xC000000EL)
#define STATUS_NO_MEMORY ((NTSTATUS)0xC0000017L)
#define STATUS_CONFLICTING_ADDRESSES ((NTSTATUS)0xC0000018L)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022L)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#define STATUS_DATA_ERROR ((NTSTATUS)0xC000003EL)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184L)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182L)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5L)
#define STATUS_DEVICE_DOES_NOT_EXIST ((NTSTATUS)0xC00000C0L)
#define STATUS_INVALID_ADDRESS ((NTSTATUS)0xC0000141L)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011L)
#define STATUS_DEVICE_HARDWARE_ERROR ((NTSTATUS)0xC0000483L)
#define STATUS_DEVICE_PROTOCOL_ERROR ((NTSTATUS)0xC0000186L)
#define STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA ((NTSTATUS)0xC01D0003L)
#define STATUS_GRAPHICS_NO_VIDEO_MEMORY ((NTSTATUS)0xC01E0100L)
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER ((NTSTATUS)0xC01E0001L)
#define STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY ((NTSTATUS)0xC01E0304L)
#define STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET ((NTSTATUS)0xC01E0312L)

/* ---- IRQL, processors, barriers ---------------------------------------- */
#define PASSIVE_LEVEL 0
#define APC_LEVEL 1
#define DISPATCH_LEVEL 2
typedef enum _MODE { KernelMode, UserMode } KPROCESSOR_MODE, MODE;
typedef enum _KWAIT_REASON { Executive } KWAIT_REASON;
#define KeMemoryBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define ReadULongNoFence(p) (*(const volatile ULONG *)(p))
#define ReadUCharNoFence(p) (*(const volatile UCHAR *)(p))
#define ReadAcquire(p) __atomic_load_n((const volatile LONG *)(p), __ATOMIC_ACQUIRE)
#define PF_SSE4_1_INSTRUCTIONS_AVAILABLE 37
KIRQL KeGetCurrentIrql(void);
ULONG KeQueryActiveProcessorCountEx(USHORT group);
ULONG KeGetCurrentProcessorNumberEx(PPROCESSOR_NUMBER number);
NTSTATUS KeGetProcessorNumberFromIndex(ULONG index, PPROCESSOR_NUMBER number);
BOOLEAN ExIsProcessorFeaturePresent(ULONG feature);
void KeEnterCriticalRegion(void);
void KeLeaveCriticalRegion(void);

/* ---- Interlocked --------------------------------------------------------- */
#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedExchange(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedExchange64(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedExchangeAdd(p, v) __atomic_fetch_add((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedExchangeAdd64(p, v) __atomic_fetch_add((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedAdd(p, v) __atomic_add_fetch((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedAdd64(p, v) __atomic_add_fetch((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedOr(p, v) __atomic_fetch_or((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedAnd(p, v) __atomic_fetch_and((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedIncrement64 InterlockedIncrement
#define InterlockedDecrement64 InterlockedDecrement
#define InterlockedCompareExchange(p, v, c) __sync_val_compare_and_swap((p), (c), (v))
#define InterlockedCompareExchange64(p, v, c) __sync_val_compare_and_swap((p), (c), (v))
#define InterlockedCompareExchangePointer(p, v, c) __sync_val_compare_and_swap((p), (c), (v))
#define InterlockedExchangePointer(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
/* The fake runs driver code on one host thread (README), so a plain compare
 * and exchange gives the 16-byte operation's result. */
static inline UCHAR InterlockedCompareExchange128(volatile LONG64 *destination, LONG64 high,
                                                  LONG64 low, LONG64 *comparand)
{
    if (destination[0] == comparand[0] && destination[1] == comparand[1]) {
        destination[0] = low;
        destination[1] = high;
        return 1;
    }
    comparand[0] = destination[0];
    comparand[1] = destination[1];
    return 0;
}

/* ---- Lists ---------------------------------------------------------------- */
static inline void InitializeListHead(PLIST_ENTRY head) { head->Flink = head->Blink = head; }
static inline BOOLEAN IsListEmpty(const LIST_ENTRY *head) { return head->Flink == head; }
static inline BOOLEAN RemoveEntryList(PLIST_ENTRY entry)
{
    PLIST_ENTRY next = entry->Flink, prev = entry->Blink;
    prev->Flink = next;
    next->Blink = prev;
    return next == prev;
}
static inline PLIST_ENTRY RemoveHeadList(PLIST_ENTRY head)
{
    PLIST_ENTRY entry = head->Flink;
    RemoveEntryList(entry);
    return entry;
}
static inline void InsertTailList(PLIST_ENTRY head, PLIST_ENTRY entry)
{
    entry->Flink = head;
    entry->Blink = head->Blink;
    head->Blink->Flink = entry;
    head->Blink = entry;
}
static inline void InsertHeadList(PLIST_ENTRY head, PLIST_ENTRY entry)
{
    entry->Flink = head->Flink;
    entry->Blink = head;
    head->Flink->Blink = entry;
    head->Flink = entry;
}

/* ---- Rtl ------------------------------------------------------------------ */
#define RtlCopyMemory(d, s, n) memcpy((d), (s), (n))
#define RtlMoveMemory(d, s, n) memmove((d), (s), (n))
#define RtlZeroMemory(d, n) memset((d), 0, (n))
#define RtlFillMemory(d, n, v) memset((d), (v), (n))
#define RtlEqualMemory(a, b, n) (memcmp((a), (b), (n)) == 0)
SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n);
#define RtlUlongByteSwap(v) __builtin_bswap32(v)
#define RtlUlonglongByteSwap(v) __builtin_bswap64(v)
#define RtlUshortByteSwap(v) __builtin_bswap16(v)
void RtlInitUnicodeString(PUNICODE_STRING string, PCWSTR source);
#define RTL_CONSTANT_STRING(s) \
    { (USHORT)(sizeof(s) - sizeof((s)[0])), (USHORT)sizeof(s), (PWSTR)(s) }
static inline LUID RtlConvertLongToLuid(LONG value)
{
    LUID luid = {(ULONG)value, value < 0 ? -1 : 0};
    return luid;
}
ULONG RtlWalkFrameChain(PVOID *callers, ULONG count, ULONG flags);

/* ---- Security ------------------------------------------------------------- */
typedef struct _SID { UCHAR Revision, SubAuthorityCount; UCHAR Authority[6]; ULONG SubAuthority[1]; }
    SID, *PSID;
typedef struct _ACL { UCHAR AclRevision, Sbz1; USHORT AclSize, AceCount, Sbz2; } ACL, *PACL;
typedef struct _SECURITY_DESCRIPTOR {
    UCHAR Revision, Sbz1;
    USHORT Control;
    PSID Owner, Group;
    PACL Sacl, Dacl;
} SECURITY_DESCRIPTOR, *PSECURITY_DESCRIPTOR;
typedef struct _LUID_AND_ATTRIBUTES { LUID Luid; ULONG Attributes; } LUID_AND_ATTRIBUTES;
typedef struct _SE_EXPORTS {
    LUID SeTcbPrivilege;
    PSID SeLocalSystemSid;
    PSID SeAliasAdminsSid;
} SE_EXPORTS, *PSE_EXPORTS;
extern PSE_EXPORTS SeExports;
#define SE_TCB_PRIVILEGE 7
#define ACL_REVISION 2
#define SECURITY_DESCRIPTOR_REVISION 1
#define SE_DACL_PROTECTED 0x1000
#define OWNER_SECURITY_INFORMATION 0x00000001u
#define DACL_SECURITY_INFORMATION 0x00000004u
#define READ_CONTROL 0x00020000u
NTSTATUS RtlCreateAcl(PACL acl, ULONG length, ULONG revision);
NTSTATUS RtlCreateSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, ULONG revision);
NTSTATUS RtlSetDaclSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, BOOLEAN present,
                                      PACL dacl, BOOLEAN defaulted);
NTSTATUS RtlSetOwnerSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, PSID owner,
                                       BOOLEAN defaulted);
NTSTATUS RtlGetDaclSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, PBOOLEAN present,
                                      PACL *dacl, PBOOLEAN defaulted);
NTSTATUS RtlGetOwnerSecurityDescriptor(PSECURITY_DESCRIPTOR descriptor, PSID *owner,
                                       PBOOLEAN defaulted);
BOOLEAN RtlEqualSid(PSID a, PSID b);
BOOLEAN SeSinglePrivilegeCheck(LUID privilege, KPROCESSOR_MODE mode);
NTSTATUS ZwQuerySecurityObject(HANDLE handle, SECURITY_INFORMATION information,
                               PSECURITY_DESCRIPTOR descriptor, ULONG length, PULONG needed);

/* ---- Objects, processes, threads ----------------------------------------- */
typedef struct _FAKE_KOBJECT *PEPROCESS, *PETHREAD, *PKTHREAD;
typedef struct _FAKE_OBJECT_TYPE *POBJECT_TYPE;
typedef struct _DEVICE_OBJECT { ULONG fake_tag; } DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef struct _DRIVER_OBJECT { PDEVICE_OBJECT DeviceObject; } DRIVER_OBJECT, *PDRIVER_OBJECT;
typedef struct _OBJECT_ATTRIBUTES {
    ULONG Length;
    HANDLE RootDirectory;
    PUNICODE_STRING ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor, SecurityQualityOfService;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;
#define OBJ_CASE_INSENSITIVE 0x00000040u
#define OBJ_KERNEL_HANDLE 0x00000200u
#define InitializeObjectAttributes(p, n, a, r, s) do { \
        (p)->Length = sizeof(OBJECT_ATTRIBUTES); (p)->RootDirectory = (r); \
        (p)->Attributes = (a); (p)->ObjectName = (n); \
        (p)->SecurityDescriptor = (s); (p)->SecurityQualityOfService = NULL; \
    } while (0)
#define THREAD_ALL_ACCESS 0x001fffffu
extern POBJECT_TYPE *PsThreadType;
extern PEPROCESS PsInitialSystemProcess;
typedef void (*PKSTART_ROUTINE)(PVOID context);
typedef struct _CLIENT_ID { HANDLE UniqueProcess, UniqueThread; } CLIENT_ID, *PCLIENT_ID;
NTSTATUS PsCreateSystemThread(PHANDLE thread, ULONG access, POBJECT_ATTRIBUTES attributes,
                              HANDLE process, PCLIENT_ID client, PKSTART_ROUTINE start,
                              PVOID context);
NTSTATUS PsTerminateSystemThread(NTSTATUS status);
PEPROCESS PsGetCurrentProcess(void);
HANDLE PsGetCurrentProcessId(void);
PETHREAD PsGetCurrentThread(void);
HANDLE PsGetCurrentThreadId(void);
HANDLE PsGetProcessId(PEPROCESS process);
BOOLEAN PsIsSystemThread(PETHREAD thread);
KPROCESSOR_MODE ExGetPreviousMode(void);
NTSTATUS ObReferenceObjectByHandle(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type,
                                   KPROCESSOR_MODE mode, PVOID *object, PVOID information);
#define ObReferenceObject(o) fake_ob_reference((PVOID)(o))
#define ObDereferenceObject(o) fake_ob_dereference((PVOID)(o))
void fake_ob_reference(PVOID object);
void fake_ob_dereference(PVOID object);
#define STATUS_INVALID_USER_BUFFER ((NTSTATUS)0xC00000E8L)
#define STATUS_DEVICE_HARDWARE_ERROR ((NTSTATUS)0xC0000483L)
#define MM_HIGHEST_USER_ADDRESS ((PVOID)(ULONG_PTR)0x7ffffffeffffULL)

void ProbeForRead(volatile VOID *address, SIZE_T bytes, ULONG alignment);
void ProbeForWrite(volatile VOID *address, SIZE_T bytes, ULONG alignment);
NTSTATUS ZwFlushKey(HANDLE key);
NTSTATUS ZwClose(HANDLE handle);

/* ---- Synchronisation: spin locks, mutexes, events, waits ----------------- */
/* Dispatcher objects start with the fake's header so that a wait can tell
 * what it waits on; KeInitialize* sets it. */
typedef struct _FAKE_DISPATCHER_HEADER { ULONG fake_type; volatile LONG signal_state; }
    FAKE_DISPATCHER_HEADER;
typedef struct _FAST_MUTEX { volatile LONG owned; KIRQL old_irql; ULONG fake_type; } FAST_MUTEX,
    *PFAST_MUTEX;
typedef struct _KMUTEX { FAKE_DISPATCHER_HEADER Header; } KMUTEX, *PKMUTEX, KMUTANT;
typedef enum _EVENT_TYPE { NotificationEvent, SynchronizationEvent } EVENT_TYPE;
typedef struct _KEVENT { FAKE_DISPATCHER_HEADER Header; EVENT_TYPE type; } KEVENT, *PKEVENT;
typedef struct _EX_RUNDOWN_REF { volatile LONG_PTR count; } EX_RUNDOWN_REF, *PEX_RUNDOWN_REF;
#define IO_NO_INCREMENT 0
void KeInitializeSpinLock(PKSPIN_LOCK lock);
void KeAcquireSpinLock(PKSPIN_LOCK lock, PKIRQL old);
void KeReleaseSpinLock(PKSPIN_LOCK lock, KIRQL old);
void KeAcquireSpinLockAtDpcLevel(PKSPIN_LOCK lock);
void KeReleaseSpinLockFromDpcLevel(PKSPIN_LOCK lock);
void ExInitializeFastMutex(PFAST_MUTEX mutex);
void ExAcquireFastMutex(PFAST_MUTEX mutex);
void ExReleaseFastMutex(PFAST_MUTEX mutex);
void KeInitializeMutex(PKMUTEX mutex, ULONG level);
LONG KeReleaseMutex(PKMUTEX mutex, BOOLEAN wait);
void KeInitializeEvent(PKEVENT event, EVENT_TYPE type, BOOLEAN state);
LONG KeSetEvent(PKEVENT event, KPRIORITY increment, BOOLEAN wait);
void KeClearEvent(PKEVENT event);
LONG KeResetEvent(PKEVENT event);
NTSTATUS KeWaitForSingleObject(PVOID object, KWAIT_REASON reason, KPROCESSOR_MODE mode,
                               BOOLEAN alertable, PLARGE_INTEGER timeout);
NTSTATUS ZwWaitForSingleObject(HANDLE handle, BOOLEAN alertable, PLARGE_INTEGER timeout);
void ExInitializeRundownProtection(PEX_RUNDOWN_REF ref);
BOOLEAN ExAcquireRundownProtection(PEX_RUNDOWN_REF ref);
void ExReleaseRundownProtection(PEX_RUNDOWN_REF ref);
void ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF ref);

/* ---- Time, timers, DPCs, work items --------------------------------------- */
LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER frequency);
void KeQuerySystemTimePrecise(PLARGE_INTEGER time);
ULONGLONG KeQueryInterruptTimePrecise(PULONGLONG qpc);
void KeStallExecutionProcessor(ULONG microseconds);
NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER interval);
typedef struct _KDPC KDPC, *PKDPC, *PRKDPC;
typedef void KDEFERRED_ROUTINE(PKDPC dpc, PVOID context, PVOID argument1, PVOID argument2);
typedef KDEFERRED_ROUTINE *PKDEFERRED_ROUTINE;
struct _KDPC {
    PKDEFERRED_ROUTINE DeferredRoutine;
    PVOID DeferredContext, SystemArgument1, SystemArgument2;
    volatile LONG queued;
    UCHAR importance;
    PROCESSOR_NUMBER target;
};
typedef enum _KDPC_IMPORTANCE { LowImportance, MediumImportance, HighImportance,
                                MediumHighImportance } KDPC_IMPORTANCE;
void KeInitializeDpc(PRKDPC dpc, PKDEFERRED_ROUTINE routine, PVOID context);
BOOLEAN KeInsertQueueDpc(PRKDPC dpc, PVOID argument1, PVOID argument2);
BOOLEAN KeRemoveQueueDpc(PRKDPC dpc);
void KeSetImportanceDpc(PRKDPC dpc, KDPC_IMPORTANCE importance);
NTSTATUS KeSetTargetProcessorDpcEx(PKDPC dpc, PPROCESSOR_NUMBER processor);
void KeFlushQueuedDpcs(void);
typedef struct _EX_TIMER *PEX_TIMER;
typedef void EXT_CALLBACK(PEX_TIMER timer, PVOID context);
typedef EXT_CALLBACK *PEXT_CALLBACK;
typedef struct _EXT_DELETE_PARAMETERS EXT_DELETE_PARAMETERS, *PEXT_DELETE_PARAMETERS;
typedef struct _EXT_SET_PARAMETERS_V0 EXT_SET_PARAMETERS, *PEXT_SET_PARAMETERS;
typedef struct _EXT_CANCEL_PARAMETERS EXT_CANCEL_PARAMETERS, *PEXT_CANCEL_PARAMETERS;
#define EX_TIMER_HIGH_RESOLUTION 0x4u
PEX_TIMER ExAllocateTimer(PEXT_CALLBACK callback, PVOID context, ULONG attributes);
BOOLEAN ExSetTimer(PEX_TIMER timer, LONGLONG due, LONGLONG period, PEXT_SET_PARAMETERS parameters);
BOOLEAN ExCancelTimer(PEX_TIMER timer, PEXT_CANCEL_PARAMETERS parameters);
BOOLEAN ExDeleteTimer(PEX_TIMER timer, BOOLEAN cancel, BOOLEAN wait, PEXT_DELETE_PARAMETERS parameters);
typedef struct _IO_WORKITEM *PIO_WORKITEM;
typedef void IO_WORKITEM_ROUTINE(PDEVICE_OBJECT device, PVOID context);
typedef IO_WORKITEM_ROUTINE *PIO_WORKITEM_ROUTINE;
typedef enum _WORK_QUEUE_TYPE { CriticalWorkQueue, DelayedWorkQueue } WORK_QUEUE_TYPE;
PIO_WORKITEM IoAllocateWorkItem(PDEVICE_OBJECT device);
void IoFreeWorkItem(PIO_WORKITEM item);
void IoQueueWorkItem(PIO_WORKITEM item, PIO_WORKITEM_ROUTINE routine, WORK_QUEUE_TYPE queue,
                     PVOID context);

/* ---- Pool and memory ------------------------------------------------------ */
typedef ULONG64 POOL_FLAGS;
#define POOL_FLAG_NON_PAGED 0x40ull
#define POOL_FLAG_PAGED 0x100ull
PVOID ExAllocatePool2(POOL_FLAGS flags, SIZE_T bytes, ULONG tag);
void ExFreePoolWithTag(PVOID p, ULONG tag);
void ExFreePool(PVOID p);
typedef struct _MDL {
    struct _MDL *Next;
    SHORT Size, MdlFlags;
    PVOID MappedSystemVa, StartVa;
    ULONG ByteCount, ByteOffset;
    /* Host: the page frame array, owned by the fake. */
    PFN_NUMBER *fake_pfns;
    PVOID fake_buffer;
} MDL, *PMDL;
typedef enum _MEMORY_CACHING_TYPE { MmNonCached, MmCached, MmWriteCombined } MEMORY_CACHING_TYPE;
typedef enum _MM_PAGE_PRIORITY { LowPagePriority, NormalPagePriority = 16,
                                 HighPagePriority = 32 } MM_PAGE_PRIORITY;
typedef enum _LOCK_OPERATION { IoReadAccess, IoWriteAccess, IoModifyAccess } LOCK_OPERATION;
#define MdlMappingNoExecute 0x40000000u
#define PAGE_READWRITE 0x04u
#define PAGE_WRITECOMBINE 0x400u
#define PAGE_NOCACHE 0x200u
typedef struct _PHYSICAL_MEMORY_RANGE { PHYSICAL_ADDRESS BaseAddress; LARGE_INTEGER NumberOfBytes; }
    PHYSICAL_MEMORY_RANGE, *PPHYSICAL_MEMORY_RANGE;
extern PVOID MmSystemRangeStart;
#define MM_SYSTEM_RANGE_START MmSystemRangeStart
PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID address);
PVOID MmAllocateContiguousMemorySpecifyCache(SIZE_T bytes, PHYSICAL_ADDRESS low,
    PHYSICAL_ADDRESS high, PHYSICAL_ADDRESS boundary, MEMORY_CACHING_TYPE cache);
PVOID MmAllocateContiguousMemory(SIZE_T bytes, PHYSICAL_ADDRESS high);
void MmFreeContiguousMemory(PVOID address);
PMDL MmAllocatePagesForMdl(PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high, PHYSICAL_ADDRESS skip,
                           SIZE_T bytes);
PMDL MmAllocatePagesForMdlEx(PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high, PHYSICAL_ADDRESS skip,
                             SIZE_T bytes, MEMORY_CACHING_TYPE cache, ULONG flags);
void MmFreePagesFromMdl(PMDL mdl);
PVOID MmMapLockedPagesSpecifyCache(PMDL mdl, KPROCESSOR_MODE mode, MEMORY_CACHING_TYPE cache,
    PVOID requested, ULONG bug_check, ULONG priority);
void MmUnmapLockedPages(PVOID address, PMDL mdl);
void MmProbeAndLockPages(PMDL mdl, KPROCESSOR_MODE mode, LOCK_OPERATION operation);
void MmUnlockPages(PMDL mdl);
PMDL IoAllocateMdl(PVOID address, ULONG length, BOOLEAN secondary, BOOLEAN charge, PVOID irp);
void IoFreeMdl(PMDL mdl);
PVOID MmMapIoSpace(PHYSICAL_ADDRESS address, SIZE_T bytes, MEMORY_CACHING_TYPE cache);
PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS address, SIZE_T bytes, ULONG protect);
void MmUnmapIoSpace(PVOID address, SIZE_T bytes);
BOOLEAN MmIsAddressValid(PVOID address);
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void);
#define MmGetMdlPfnArray(mdl) ((mdl)->fake_pfns)
#define MmGetMdlByteCount(mdl) ((mdl)->ByteCount)
#define MmGetMdlByteOffset(mdl) ((mdl)->ByteOffset)
#define MmGetSystemAddressForMdlSafe(mdl, priority) fake_mdl_system_address((mdl), (priority))
PVOID fake_mdl_system_address(PMDL mdl, ULONG priority);

/* ---- Register and port access (the fake device model, fakewdk.h) ----------- */
void WRITE_REGISTER_ULONG(volatile ULONG *reg, ULONG value);
ULONG READ_REGISTER_ULONG(volatile ULONG *reg);
void WRITE_PORT_UCHAR(PUCHAR port, UCHAR value);
void WRITE_PORT_USHORT(PUSHORT port, USHORT value);
void WRITE_PORT_ULONG(PULONG port, ULONG value);
UCHAR READ_PORT_UCHAR(PUCHAR port);
USHORT READ_PORT_USHORT(PUSHORT port);
ULONG READ_PORT_ULONG(PULONG port);

/* ---- Registry ---------------------------------------------------------- */
typedef enum _KEY_VALUE_INFORMATION_CLASS { KeyValueBasicInformation, KeyValueFullInformation,
    KeyValuePartialInformation } KEY_VALUE_INFORMATION_CLASS;
typedef struct _KEY_VALUE_PARTIAL_INFORMATION {
    ULONG TitleIndex, Type, DataLength;
    UCHAR Data[1];
} KEY_VALUE_PARTIAL_INFORMATION, *PKEY_VALUE_PARTIAL_INFORMATION;
#define REG_BINARY 3u
#define REG_DWORD 4u
#define REG_QWORD 11u
#define REG_SZ 1u
#define REG_OPTION_NON_VOLATILE 0u
#define REG_OPTION_VOLATILE 1u
#define REG_OPTION_OPEN_LINK 8u
#define KEY_QUERY_VALUE 0x0001u
#define KEY_SET_VALUE 0x0002u
NTSTATUS ZwOpenKey(PHANDLE key, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSTATUS ZwOpenKeyEx(PHANDLE key, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG options);
NTSTATUS ZwCreateKey(PHANDLE key, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG index,
                     PUNICODE_STRING class_name, ULONG options, PULONG disposition);
NTSTATUS ZwQueryValueKey(HANDLE key, PUNICODE_STRING name, KEY_VALUE_INFORMATION_CLASS kind,
                         PVOID information, ULONG length, PULONG result_length);
NTSTATUS ZwFlushKey(HANDLE key);
NTSTATUS ZwSetValueKey(HANDLE key, PUNICODE_STRING name, ULONG index, ULONG type, PVOID data,
                       ULONG size);
NTSTATUS ZwDeleteValueKey(HANDLE key, PUNICODE_STRING name);

/* ---- PnP resources --------------------------------------------------------- */
typedef enum _INTERFACE_TYPE { InterfaceTypeUndefined = -1, Internal, Isa, PCIBus = 5 } INTERFACE_TYPE;
#define CmResourceTypeNull 0
#define CmResourceTypePort 1
#define CmResourceTypeInterrupt 2
#define CmResourceTypeMemory 3
#pragma pack(push, 4)
typedef struct _CM_PARTIAL_RESOURCE_DESCRIPTOR {
    UCHAR Type, ShareDisposition;
    USHORT Flags;
    union {
        struct { PHYSICAL_ADDRESS Start; ULONG Length; } Generic, Port, Memory;
        struct { ULONG Level, Vector; ULONG_PTR Affinity; } Interrupt;
    } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;
#pragma pack(pop)
typedef struct _CM_PARTIAL_RESOURCE_LIST {
    USHORT Version, Revision;
    ULONG Count;
    CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
} CM_PARTIAL_RESOURCE_LIST;
typedef struct _CM_FULL_RESOURCE_DESCRIPTOR {
    INTERFACE_TYPE InterfaceType;
    ULONG BusNumber;
    CM_PARTIAL_RESOURCE_LIST PartialResourceList;
} CM_FULL_RESOURCE_DESCRIPTOR, *PCM_FULL_RESOURCE_DESCRIPTOR;
typedef struct _CM_RESOURCE_LIST {
    ULONG Count;
    CM_FULL_RESOURCE_DESCRIPTOR List[1];
} CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;
typedef struct _PCI_COMMON_HEADER {
    USHORT VendorID, DeviceID, Command, Status;
    UCHAR RevisionID, ProgIf, SubClass, BaseClass;
    UCHAR CacheLineSize, LatencyTimer, HeaderType, BIST;
    union {
        struct { ULONG BaseAddresses[6]; ULONG CIS; USHORT SubVendorID, SubSystemID;
                 ULONG ROMBaseAddress; UCHAR CapabilitiesPtr; UCHAR Reserved1[3];
                 ULONG Reserved2; UCHAR InterruptLine, InterruptPin, MinimumGrant,
                 MaximumLatency; } type0;
    } u;
} PCI_COMMON_HEADER, *PPCI_COMMON_HEADER;
NTSTATUS IoGetDevicePropertyData(PDEVICE_OBJECT device, const DEVPROPKEY *key, LCID lcid,
                                 ULONG flags, ULONG size, PVOID data, PULONG required,
                                 PDEVPROPTYPE type);

/* ---- Power ---------------------------------------------------------------- */
typedef enum _DEVICE_POWER_STATE { PowerDeviceUnspecified, PowerDeviceD0, PowerDeviceD1,
    PowerDeviceD2, PowerDeviceD3 } DEVICE_POWER_STATE;
typedef enum _POWER_ACTION { PowerActionNone, PowerActionReserved, PowerActionSleep,
    PowerActionHibernate, PowerActionShutdown, PowerActionShutdownReset,
    PowerActionShutdownOff, PowerActionWarmEject } POWER_ACTION;
typedef DEVICE_POWER_STATE IN_DEVICE_POWER_STATE;
typedef POWER_ACTION IN_POWER_ACTION;

/* Driver entry. */
typedef NTSTATUS DRIVER_INITIALIZE(PDRIVER_OBJECT driver, PUNICODE_STRING registry_path);

#endif
