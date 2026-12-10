/* SPDX-License-Identifier: MIT */
/* Replay the retained-ring lifecycle against the full same-boot miniport.
 * The guest page and RM models keep descriptors stable across adapter starts. */
#include "fakewdk.h"
#include "ctest.h"

static int raised;
static unsigned fast_held;
static NTSTATUS delete_override;
static void (*after_unlock)(FAST_MUTEX *);

static KIRQL adopt_irql(void) { return raised ? APC_LEVEL : KeGetCurrentIrql(); }

static void adopt_lock(PFAST_MUTEX mutex)
{
    ExAcquireFastMutex(mutex);
    ++fast_held;
}

static NTSTATUS adopt_wait(PVOID object, KWAIT_REASON reason, KPROCESSOR_MODE mode,
                           BOOLEAN alertable, PLARGE_INTEGER timeout)
{
    CHECK(!fast_held);
    return KeWaitForSingleObject(object, reason, mode, alertable, timeout);
}

static void adopt_unlock(PFAST_MUTEX mutex)
{
    CHECK(fast_held);
    ExReleaseFastMutex(mutex);
    --fast_held;
    if (after_unlock)
        after_unlock(mutex);
}

static NTSTATUS adopt_delete(HANDLE key, PUNICODE_STRING name)
{
    return delete_override ? delete_override : ZwDeleteValueKey(key, name);
}

/* The volatile unload key has the protected empty DACL requested by the driver. */
static NTSTATUS adopt_query_security(HANDLE key, SECURITY_INFORMATION information,
                                    PSECURITY_DESCRIPTOR descriptor, ULONG length,
                                    PULONG needed)
{
    static ACL empty_acl;
    const NTSTATUS status = ZwQuerySecurityObject(key, information, descriptor, length, needed);
    if (status != STATUS_SUCCESS)
        return status;
    CHECK(RtlCreateAcl(&empty_acl, sizeof(empty_acl), ACL_REVISION) == STATUS_SUCCESS);
    return RtlSetDaclSecurityDescriptor(descriptor, TRUE, &empty_acl, FALSE);
}

static PVOID adopt_allocate(SIZE_T, PHYSICAL_ADDRESS, PHYSICAL_ADDRESS,
                            PHYSICAL_ADDRESS, MEMORY_CACHING_TYPE);
static void adopt_free(PVOID);
static BOOLEAN adopt_is_valid(PVOID);
static PHYSICAL_ADDRESS adopt_physical(PVOID);
static ULONG adopt_read(volatile ULONG *);
static void adopt_write(volatile ULONG *, ULONG);

#define KeGetCurrentIrql adopt_irql
#define KeWaitForSingleObject adopt_wait
#define ExAcquireFastMutex adopt_lock
#define ExReleaseFastMutex adopt_unlock
#define ZwDeleteValueKey adopt_delete
#define ZwQuerySecurityObject adopt_query_security
#define MmAllocateContiguousMemorySpecifyCache adopt_allocate
#define MmFreeContiguousMemory adopt_free
#define MmIsAddressValid adopt_is_valid
#define MmGetPhysicalAddress adopt_physical
#define READ_REGISTER_ULONG adopt_read
#define WRITE_REGISTER_ULONG adopt_write
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop
#undef KeGetCurrentIrql
#undef KeWaitForSingleObject
#undef ExAcquireFastMutex
#undef ExReleaseFastMutex
#undef ZwDeleteValueKey
#undef ZwQuerySecurityObject
#undef MmAllocateContiguousMemorySpecifyCache
#undef MmFreeContiguousMemory
#undef MmIsAddressValid
#undef MmGetPhysicalAddress
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG

static void ascii_registry_name(const WCHAR *wide, char *name, size_t capacity)
{
    size_t i = 0;
    for (; wide[i]; ++i) {
        CHECK(wide[i] <= 0x7f && i + 1 < capacity);
        name[i] = (char)wide[i];
    }
    name[i] = 0;
}

static ULONGLONG trace(const WCHAR *name)
{
    char ascii[96];
    ULONGLONG value;
    ascii_registry_name(name, ascii, sizeof(ascii));
    return fake_registry_value(ascii, NULL, &value, sizeof(value), NULL) == 0 ?
        value : ~(ULONGLONG)0;
}

static void put_value(const WCHAR *name, ULONG type, const void *data, ULONG length)
{
    char ascii[96];
    ascii_registry_name(name, ascii, sizeof(ascii));
    fake_registry_seed(ascii, type, data, length);
}

/* Guest RAM: page i has PFN pfn_base + i + pfn_shift[i] while mapped. */
#define POOL 32
static unsigned char pages[POOL][PAGE_SIZE] __attribute__((aligned(4096)));
static int allocated[POOL], mapped[POOL], freed[POOL], pfn_shift[POOL];
static const uint64_t pfn_base = 0x27ffc0;
static int page_index(const void *p)
{
    const uintptr_t address = (uintptr_t)p, base = (uintptr_t)pages;
    if (address < base || address - base >= sizeof(pages))
        return -1;
    return (int)((address - base) / PAGE_SIZE);
}
static PVOID adopt_allocate(SIZE_T bytes, PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high,
                            PHYSICAL_ADDRESS boundary, MEMORY_CACHING_TYPE cache)
{
    CHECK(bytes == PAGE_SIZE && low.QuadPart == 0 && high.QuadPart == -1 &&
          boundary.QuadPart == 0 && cache == MmNonCached);
    for (int i = 0; i < POOL; ++i)
        if (!allocated[i]) { allocated[i] = mapped[i] = 1; memset(pages[i], 0x5a, PAGE_SIZE); return pages[i]; }
    return NULL;
}
static int host_refs[POOL];
static void adopt_free(void *p)
{
    int i = page_index(p);
    CHECK(i >= 0 && allocated[i] && !host_refs[i]);
    allocated[i] = mapped[i] = 0;
    freed[i] = 1;
}
static BOOLEAN adopt_is_valid(PVOID p)
{ CHECK((uintptr_t)p >= (uintptr_t)pages); int i = page_index(p); return i >= 0 && mapped[i]; }
static PHYSICAL_ADDRESS adopt_physical(void *p)
{
    int i = page_index(p);
    PHYSICAL_ADDRESS pa = {0};
    if (i >= 0 && mapped[i])
        pa.QuadPart = (int64_t)(((pfn_base + (uint64_t)i + (uint64_t)pfn_shift[i]) << PAGE_SHIFT) +
                                ((uintptr_t)p - (uintptr_t)pages[i]));
    return pa;
}
static void *page_of_pfn(uint64_t pfn)
{
    for (int i = 0; i < POOL; ++i)
        if (mapped[i] && pfn_base + (uint64_t)i + (uint64_t)pfn_shift[i] == pfn) return pages[i];
    return NULL;
}
static uint64_t pfn_of(const void *p) { return (uint64_t)adopt_physical((void *)p).QuadPart >> PAGE_SHIFT; }
static ULONG *pos(void *page, int offset) { return (ULONG *)((unsigned char *)page + offset); }

/* BAR0 and the host. The host keeps the first valid ring pair it is given
 * (the plugin's "Ring is already valid" behaviour) and serves the send ring
 * from that page: the message descriptor at offset 0, put at +8, get at +12.
 * It also keeps the RM session the way the 535 plugin did natively (G03,
 * 2026-12-03): after an accepted function 47 the rings are invalid and every
 * kick is ignored; without it, guest info is answered 0x40 once the VGX
 * version is set, a second ALLOC_ROOT of a live client is a duplicate
 * (0xff100004), and freeing the client drops it and every object below it, so
 * the root can be allocated again. */
static ULONG bar[OSVGPU_BAR0_BYTES / 4];
static unsigned descriptor_writes, doorbells, host_messages;
static uint64_t host_send_pfn, host_recv_pfn;
static int host_alive = 1, host_vgx_set;
static ULONG host_last_function;
#define HOST_DUPLICATE 0xff100004u
#define HOST_VGX_ALREADY 0x40u
#define HOST_BAD_CLIENT 0x19u       /* stand-in for RM's refusal codes */
#define HOST_BAD_PARENT 0x1fu
static struct { ULONG handle, parent; int live; } objects[32];
static unsigned host_free_forms = 1;  /* bit 0: parent 0 accepted; bit 1: parent = client */
static int host_free_ignored, host_drop_next, host_frees, host_allocs;
static int rpc_changes_descriptors, rpc_leaves_reply;
static int live(ULONG handle)
{
    for (unsigned i = 0; i < 32; ++i) if (objects[i].live && objects[i].handle == handle) return 1;
    return 0;
}
static unsigned live_count(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < 32; ++i) n += objects[i].live != 0;
    return n;
}
static ULONG host_add(ULONG handle, ULONG parent)
{
    if (live(handle)) return HOST_DUPLICATE;
    if (parent != 0 && !live(parent)) return HOST_BAD_PARENT;
    for (unsigned i = 0; i < 32; ++i)
        if (!objects[i].live) { objects[i].handle = handle; objects[i].parent = parent; objects[i].live = 1; ++host_allocs; return 0; }
    CHECK(0);
    return 0;
}
static void host_drop(ULONG handle)
{
    for (unsigned i = 0; i < 32; ++i)
        if (objects[i].live && objects[i].parent == handle) host_drop(objects[i].handle);
    for (unsigned i = 0; i < 32; ++i)
        if (objects[i].live && objects[i].handle == handle) objects[i].live = 0;
}
/* Card #601: the host's GR static info (function 156), served window by
 * window as the 535 plugin does: RM error 0xff000001 past the blob's end. */
#include "../nvumd_geometry_fixture.h"
static uint8_t host_gr_blob[OSVGPU_TEST_GR_BLOB_BYTES];
/* host_gr_fault: 1 = no reply to function 156, 2 = a reply of the wrong
 * length. */
static int host_gr_refused, host_gr_fault;
static ULONG host_handle(uint32_t *m)
{
    const uint32_t *payload = m + OSVGPU_RPC_HEADER_BYTES / 4;
    host_last_function = m[3];
    switch (m[3]) {
    case OSVGPU_FN_NOP: return 0;
    case OSVGPU_FN_SET_GUEST_SYSTEM_INFO:
        if (host_vgx_set) return HOST_VGX_ALREADY;
        host_vgx_set = 1;
        return 0;
    case OSVGPU_FN_ALLOC_ROOT: return host_add(payload[0], 0);
    case OSVGPU_FN_ALLOC_SHARE_DEVICE:
        return live(payload[0]) ? host_add(payload[1], payload[0]) : HOST_BAD_CLIENT;
    case OSVGPU_FN_ALLOC_SUBDEVICE:
        return live(payload[2]) ? host_add(payload[4], payload[3]) : HOST_BAD_CLIENT;
    case OSVGPU_FN_GET_STATIC_INFO: return live(0xc1d20001u) ? 0 : HOST_BAD_CLIENT;
    case OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO:
        CHECK(m[2] == OSVGPU_STATIC_WINDOW_MESSAGE(payload[1]));
        if (host_gr_refused || payload[1] == 0 || payload[0] > sizeof(host_gr_blob) ||
            payload[1] > sizeof(host_gr_blob) - payload[0])
            return 0xff000001u;
        memcpy(m + OSVGPU_RPC_HEADER_BYTES / 4 + 2, host_gr_blob + payload[0], payload[1]);
        if (host_gr_fault == 2) m[2] += 8;
        return 0;
    case OSVGPU_FN_ALLOC_MEMORY: {
        const uint64_t pfn = (uint64_t)payload[0x38 / 4] |
            ((uint64_t)payload[0x3c / 4] << 32);
        const int i = page_index(page_of_pfn(pfn));
        CHECK(payload[0x28 / 4] == 1 && i >= 0);
        const ULONG result = host_add(payload[2], payload[1]);
        if (result == 0) host_refs[i] = 1;
        return result;
    }
    case OSVGPU_FN_FREE:
        ++host_frees;
        CHECK(payload[0] == payload[2]);                 /* only client frees here */
        if (!(host_free_forms & (payload[1] == 0 ? 1u : payload[1] == payload[0] ? 2u : 0u)))
            return HOST_BAD_PARENT;
        if (!live(payload[0])) return HOST_BAD_CLIENT;
        if (host_free_ignored) { host_free_ignored = 0; return 0; }
        host_drop(payload[0]);
        memset(host_refs, 0, sizeof(host_refs));
        return 0;
    case OSVGPU_FN_UNLOADING_GUEST_DRIVER:
        host_alive = 0; host_vgx_set = 0;                 /* "RPC RINGs are not valid" after */
        return 0;
    default: CHECK(0); return 0;
    }
}
static ULONG reg(ULONG offset) { return bar[(OSVGPU_BAR0_RPC + offset) / 4]; }
static void host_doorbell(void)
{
    void *send = page_of_pfn(host_send_pfn), *recv = page_of_pfn(host_recv_pfn);
    uint64_t message_pfn;
    int in_page;
    ++doorbells;
    if (!host_alive || send == NULL || recv == NULL) return;
    while (*pos(send, 12) != *pos(send, 8)) {
        CHECK(osvgpu_ring_desc_decode(*pos(send, 4), *pos(send, 0), &message_pfn, &in_page) == OSVGPU_OK);
        CHECK(!in_page);
        uint32_t *message = page_of_pfn(message_pfn);
        CHECK(message != NULL);
        if ((host_drop_next && message[3] != OSVGPU_FN_SET_GUEST_SYSTEM_INFO) ||
            (host_gr_fault == 1 && message[3] == OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO)) {
            host_drop_next = 0;
            /* Result dword appeared without a consumed send or posted reply. */
            message[4] = HOST_BAD_PARENT;
            return;
        }
        if (rpc_changes_descriptors && message[3] == OSVGPU_FN_FREE)
            bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_LO) / 4] = 0;
        message[4] = host_handle(message);                /* RM result */
        *pos(send, 12) = osvgpu_ring_advance_put(*pos(send, 12));
        *pos(recv, 8) = osvgpu_ring_advance_put(*pos(recv, 8));
        ++host_messages;
    }
}
static ULONG adopt_read(volatile ULONG *r) { return *r; }
static void adopt_write(volatile ULONG *r, ULONG v)
{
    const ULONG offset = (ULONG)((r - bar) * 4) - OSVGPU_BAR0_RPC;
    *r = v;
    if (offset == OSVGPU_RPC_SEND_LO || offset == OSVGPU_RPC_SEND_HI ||
        offset == OSVGPU_RPC_RECV_LO || offset == OSVGPU_RPC_RECV_HI) {
        uint64_t pfn; int in_page;
        ++descriptor_writes;
        if (offset == OSVGPU_RPC_SEND_LO && host_send_pfn == 0 &&
            osvgpu_ring_desc_decode(reg(OSVGPU_RPC_SEND_HI), v, &pfn, &in_page) == OSVGPU_OK)
            host_send_pfn = pfn;
        if (offset == OSVGPU_RPC_RECV_LO && host_recv_pfn == 0 &&
            osvgpu_ring_desc_decode(reg(OSVGPU_RPC_RECV_HI), v, &pfn, &in_page) == OSVGPU_OK)
            host_recv_pfn = pfn;
    }
    if (offset == OSVGPU_RPC_DOORBELL) host_doorbell();
}


#define ID L"PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE&REV_A1\\4&28aa03cd&0&0012"
#define OTHER L"PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE&REV_A1\\4&28aa03cd&0&0018"
#define ROOT 0xc1d00001u
#define DEVICE 0xc1d10001u
#define SUBDEVICE 0xc1d20001u

static void reset_world(void)
{
    CHECK(!fake_registry_open_handles() && !fast_held);
    fake_reset();
    KeInitializeMutex(&osvgpu_wddm_unload_mutex, 0);
    MmSystemRangeStart = pages;
    memset(bar, 0, sizeof(bar));
    memset(allocated, 0, sizeof(allocated)); memset(mapped, 0, sizeof(mapped));
    memset(freed, 0, sizeof(freed)); memset(pfn_shift, 0, sizeof(pfn_shift));
    memset(objects, 0, sizeof(objects));
    descriptor_writes = doorbells = host_messages = 0;
    host_send_pfn = host_recv_pfn = 0; host_alive = 1; host_vgx_set = 0;
    host_free_forms = 1; host_free_ignored = host_drop_next = host_frees = host_allocs = 0;
    rpc_changes_descriptors = rpc_leaves_reply = 0;
    memset(host_refs, 0, sizeof(host_refs));
    osvgpu_test_gr_blob(host_gr_blob); host_gr_refused = host_gr_fault = 0;
    after_unlock = NULL;
    delete_override = 0; raised = 0;
}
static void fresh(osvgpu_wddm_adapter *a, const wchar_t *id)
{
    memset(a, 0, sizeof(*a)); a->bar0 = bar; a->bar0_length = sizeof(bar);
    ExInitializeFastMutex(&a->rpc_mutex);
    ExInitializeFastMutex(&a->escape_mutex);
    UNICODE_STRING instance;
    RtlInitUnicodeString(&instance, id);
    CHECK(instance.Length + sizeof(WCHAR) <= sizeof(a->source_identity_instance));
    memcpy(a->source_identity_instance, id, instance.Length + sizeof(WCHAR));
    a->source_identity_chars = instance.Length / sizeof(WCHAR);
}
/* StartDevice up to its RM objects: rings, a message page, guest info, then
 * the root client, device, subdevice and static info. */
static NTSTATUS start(osvgpu_wddm_adapter *a)
{
    NTSTATUS status = osvgpu_wddm_prepare_rings(a);
    if (!NT_SUCCESS(status)) return status;
    if (a->message_page == NULL) a->message_page = osvgpu_wddm_alloc_page();
    status = osvgpu_wddm_rpc_guest_info(a);
    if (!NT_SUCCESS(status)) { osvgpu_wddm_free_unpublished(a); return status; }
    return osvgpu_wddm_setup_objects(a);
}
/* The session a working start leaves on the host: one of each. */
static int working(const osvgpu_wddm_adapter *a)
{
    return a->object_stage == 4 && !a->rpc_poisoned && a->guest_info_complete &&
        live(ROOT) && live(DEVICE) && live(SUBDEVICE) && live_count() == 3;
}
/* RPCs of a running driver: each one moves both rings by one entry. */
static void run(osvgpu_wddm_adapter *a, unsigned count)
{
    while (count--) {
        uint32_t hi, lo;
        ((uint32_t *)a->message_page)[3] = OSVGPU_FN_NOP;
        CHECK(osvgpu_ring_desc_encode(pfn_of(a->message_page), 0, &hi, &lo) == OSVGPU_OK);
        *pos(a->send_page, 0) = lo; *pos(a->send_page, 4) = hi;
        *pos(a->send_page, 8) = osvgpu_ring_advance_put(*pos(a->send_page, 8));
        bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_PUT) / 4] = *pos(a->send_page, 8);
        host_doorbell();
        *pos(a->recv_page, 12) = *pos(a->recv_page, 8);
    }
}
/* Offer a competing ordinary exchange precisely when StopDevice releases
 * rpc_mutex, both before its FREE and immediately after the FREE reply. */
static osvgpu_wddm_adapter *interleaved;
static unsigned interleave_attempts;
static void interleave_rpc(FAST_MUTEX *mutex)
{
    if (mutex != &interleaved->rpc_mutex || interleave_attempts == 2)
        return;
    if (interleave_attempts == 1 && host_last_function != OSVGPU_FN_FREE)
        return;
    ++interleave_attempts;
    const unsigned before = doorbells;
    after_unlock = NULL;
    CHECK(osvgpu_wddm_rpc_exchange(interleaved, OSVGPU_FN_NOP,
        OSVGPU_RPC_HEADER_BYTES, 0) == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(doorbells == before);
    after_unlock = interleave_rpc;
}

static osvgpu_wddm_adapter *late_reply_adapter;
static void leave_late_reply(FAST_MUTEX *mutex)
{
    if (mutex == &late_reply_adapter->rpc_mutex && host_last_function == OSVGPU_FN_FREE) {
        *pos(late_reply_adapter->recv_page, 8) =
            osvgpu_ring_advance_put(*pos(late_reply_adapter->recv_page, 8));
        after_unlock = NULL;
    }
}

/* StopDevice then RemoveDevice. The published transport pages stay. */
static void stop_and_remove(osvgpu_wddm_adapter *a)
{
    if (rpc_leaves_reply) {
        late_reply_adapter = a;
        after_unlock = leave_late_reply;
    }
    osvgpu_wddm_record_adopt_state(a);
    osvgpu_wddm_free_unpublished(a);
    osvgpu_wddm_release_adopt_session_pages(a);
    CHECK(fake_locks_held() == 0 && !fake_registry_open_handles() && !fast_held);
}
static const osvgpu_wddm_adopt_record *stored(const WCHAR *id)
{
    static osvgpu_wddm_adopt_record record;
    char name[96];
    ascii_registry_name(id, name, sizeof(name));
    return fake_registry_value(name, NULL, &record, sizeof(record), NULL) == 0 ?
        &record : NULL;
}
static void delete_record(void)
{
    UNICODE_STRING name;
    HANDLE key;
    RtlInitUnicodeString(&name, ID);
    CHECK(ZwOpenKey(&key, KEY_SET_VALUE, NULL) == STATUS_SUCCESS);
    CHECK(ZwDeleteValueKey(key, &name) == STATUS_SUCCESS);
    CHECK(ZwClose(key) == STATUS_SUCCESS);
}

static void refuse(osvgpu_wddm_adapter *n, ULONG code)
{
    const unsigned writes = descriptor_writes, bells = doorbells;
    const unsigned long traces = fake_registry_value_writes("RingAdoptTrace");
    CHECK(osvgpu_wddm_prepare_rings(n) == STATUS_DEVICE_CONFIGURATION_ERROR);
    if (raised) {
        const volatile ULONG *regs = (volatile ULONG *)((PUCHAR)n->bar0 + OSVGPU_BAR0_RPC);
        const osvgpu_wddm_ring_pair observed = {
            (ULONGLONG)regs[OSVGPU_RPC_SEND_HI / 4] << 32 | regs[OSVGPU_RPC_SEND_LO / 4],
            (ULONGLONG)regs[OSVGPU_RPC_RECV_HI / 4] << 32 | regs[OSVGPU_RPC_RECV_LO / 4],
        };
        CHECK(osvgpu_wddm_adopt_rings(n, observed) == code);
        CHECK(fake_registry_value_writes("RingAdoptTrace") == traces);
    } else
        CHECK(trace(L"RingAdoptTrace") == code);
    CHECK(n->send_page == NULL && n->recv_page == NULL && n->message_page == NULL);
    CHECK(!n->rings_adopted && !n->rings_published);
    CHECK(descriptor_writes == writes && doorbells == bells);
}
/* A running instance that was stopped and has left its record. */
static void stopped(osvgpu_wddm_adapter *old)
{
    reset_world(); fresh(old, ID);
    CHECK(start(old) == STATUS_SUCCESS && working(old));
    CHECK(descriptor_writes == 4 && host_send_pfn == old->send_pfn);
    run(old, 82);
    stop_and_remove(old);
    const ULONGLONG proof = trace(L"UnloadProofStatusTrace");
    CHECKF(stored(ID) != NULL, "unload proof status %#llx", (unsigned long long)proof);
}
/* One enable on adopted rings; the host's answer to message 1 is traced. */
static NTSTATUS enable(osvgpu_wddm_adapter *n)
{
    const unsigned writes = descriptor_writes;
    fresh(n, ID);
    const NTSTATUS status = start(n);
    CHECK(trace(L"RingAdoptTrace") == OSVGPU_ADOPT_DONE && n->rings_adopted);
    CHECK(descriptor_writes == writes && stored(ID) == NULL);
    return status;
}

/* V3 reader's registry contract from card #393. It requires the exact
 * byte count, then reads a binary record with version 3 and mode 3. */
static BOOLEAN v3_reader_accepts(void)
{
    enum { record_size = 72 };
    ULONG storage[(offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + record_size) / sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)storage;
    UNICODE_STRING name;
    ULONG bytes;
    RtlInitUnicodeString(&name, ID);
    HANDLE key;
    CHECK(ZwOpenKey(&key, KEY_QUERY_VALUE, NULL) == STATUS_SUCCESS);
    const NTSTATUS status = ZwQueryValueKey(key, &name, KeyValuePartialInformation, value,
                                            sizeof(storage), &bytes);
    CHECK(ZwClose(key) == STATUS_SUCCESS);
    return status == STATUS_SUCCESS &&
        bytes == sizeof(storage) && value->Type == REG_BINARY &&
        value->DataLength == record_size && value->Data[0] == 3 &&
        value->Data[4] == OSVGPU_ADOPT_MODE;
}

static void allocate_session_pages(osvgpu_wddm_adapter *a)
{
    PVOID *const pages[] = {
        &a->ce_userd_page, &a->ce_gpfifo_page, &a->ce_push_page,
        &a->graphics_userd_page, &a->graphics_gpfifo_page, &a->graphics_push_page,
        &a->nvenc_userd_page, &a->nvenc_gpfifo_page, &a->nvenc_push_page,
        &a->shared_compute.userd_page, &a->shared_compute.gpfifo_page, &a->shared_compute.push_page,
        &a->destination_page, &a->system_memory_page, &a->graphics_target_page,
    };
    for (unsigned i = 0; i < RTL_NUMBER_OF(pages); ++i)
        CHECK(osvgpu_wddm_alloc_system_page(a, pages[i], 0xc1d80000u + i,
            osvgpu_wddm_next_rpc_sequence(a)) == STATUS_SUCCESS);
}

static unsigned guest_pages(void)
{
    unsigned count = 0;
    for (unsigned i = 0; i < POOL; ++i) count += allocated[i] != 0;
    return count;
}

/* NVIDIA's record query and a GPU_GET_FERMI_TPC_INFO escape, through the
 * miniport's own handlers. */
static uint8_t nv_record[OSVGPU_NVUMD_RECORD_BYTES];
static uint8_t nv_escape[0x4c];
static NTSTATUS nvumd_record(osvgpu_wddm_adapter *a)
{
    DXGKARG_QUERYADAPTERINFO query = {
        .Type = DXGKQAITYPE_UMDRIVERPRIVATE, .pOutputData = nv_record,
        .OutputDataSize = sizeof(nv_record),
    };
    memset(nv_record, 0xa5, sizeof(nv_record));
    return osvgpu_wddm_query_adapter_info(a, &query);
}
static NTSTATUS nvumd_tpc_info(osvgpu_wddm_adapter *a, ULONG gpc)
{
    memset(nv_escape, 0, sizeof(nv_escape));
    osvgpu_nvesc_put32(nv_escape, 0, OSVGPU_NVESC_MAGIC);
    osvgpu_nvesc_put32(nv_escape, 4, OSVGPU_NVESC_VERSION);
    osvgpu_nvesc_put32(nv_escape, 8, sizeof(nv_escape));
    osvgpu_nvesc_put32(nv_escape, 0x0c, OSVGPU_NVESC_TAG);
    osvgpu_nvesc_put32(nv_escape, OSVGPU_NVESC_ID_OFFSET, OSVGPU_NVESC_RM_CONTROL);
    osvgpu_nvesc_put32(nv_escape, OSVGPU_NVESC_RM_CMD_OFFSET, OSVGPU_NVESC_RM_TPC_INFO);
    osvgpu_nvesc_put32(nv_escape, OSVGPU_NVESC_RM_SIZE_OFFSET, 8);
    osvgpu_nvesc_put32(nv_escape, OSVGPU_NVESC_RM_PARAMS_OFFSET, gpc);
    return osvgpu_wddm_nvumd_escape(a, nv_escape, sizeof(nv_escape));
}
static void test_wddm_same_boot_adopt(void)
{
    static osvgpu_wddm_adapter old, n, m;
    osvgpu_wddm_adopt_record r;

    /* Cold start: no descriptors, no record, no session work. */
    reset_world(); fresh(&n, ID);
    CHECK(start(&n) == STATUS_SUCCESS && trace(L"RingAdoptTrace") == OSVGPU_ADOPT_NONE);
    /* Card #601: a build that reads the GR geometry (GPU-MMU) adds three
     * function 156 reads. */
    CHECK(!n.rings_adopted && descriptor_writes == 4 &&
          host_messages == (OSVGPU_WDDM_NVUMD_GEOMETRY ? 8u : 5u) && working(&n));
    CHECK(trace(L"SessionResumeTrace") == ~0ull && host_frees == 0);
    puts("cold start unchanged");

#if OSVGPU_WDDM_NVUMD_GEOMETRY
    /* Card #601: StartDevice read the host's GR geometry (three windows of
     * function 156); NVIDIA's record and GR controls carry it. */
    CHECK(n.nvumd_geometry_valid && trace(L"NvUmdGeometryTrace") == 0);
    CHECK(n.nvumd_geometry.gpc_count == 11 && n.nvumd_geometry.gpc_mask == 0xf7f &&
          n.nvumd_geometry.num_sm == 128 && n.nvumd_geometry.num_tpc == 64);
    CHECK(nvumd_record(&n) == STATUS_SUCCESS);
    CHECK(osvgpu_nvumd_get32(nv_record, OSVGPU_NVUMD_OFF_GPC_COUNT) == 11 &&
          osvgpu_nvumd_get32(nv_record, OSVGPU_NVUMD_OFF_TPC_COUNT) == 64);
    CHECK(nvumd_record(NULL) == STATUS_NOT_SUPPORTED);
    CHECK(nvumd_tpc_info(&n, 9) == STATUS_SUCCESS && nv_escape[0x48] == 0x3e);
    puts("GR geometry from the host reaches the NVIDIA record and controls");
#else
    /* Card #601: a default build makes no function 156 call, has no
     * geometry and refuses NVIDIA's record and GR controls. */
    CHECK(!n.nvumd_geometry_valid && trace(L"NvUmdGeometryTrace") == ~0ull);
    CHECK(nvumd_record(&n) == STATUS_NOT_SUPPORTED);
    CHECK(nvumd_tpc_info(&n, 0) == STATUS_INVALID_PARAMETER);
    puts("default build: no function 156, NVIDIA record and GR controls refused");
#endif

    /* The mock host is the native one: a second root is a duplicate, and
     * guest info is answered 0x40, while the session lives. */
    CHECK(host_add(ROOT, 0) == HOST_DUPLICATE);
    { uint32_t msg[64] = {0}; msg[3] = OSVGPU_FN_SET_GUEST_SYSTEM_INFO;
      CHECK(host_handle(msg) == HOST_VGX_ALREADY); }
    puts("mock host keeps the session like the 535 plugin");

    /* Disable frees the root client and records; enable adopts, takes 0x40
     * for message 1, allocates the root again and starts. Three cycles. */
    stopped(&old);
    r = *stored(ID);
    CHECK(r.version == 4 && r.flags == OSVGPU_ADOPT_MODE && r.session_state == 0);
    CHECK(r.send_pfn == old.send_pfn && r.recv_pfn == old.recv_pfn &&
           r.message_pfn == pfn_of(old.message_page));
    CHECK(r.send_va == (uint64_t)(ULONG_PTR)old.send_page && r.message_va == (uint64_t)(ULONG_PTR)old.message_page);
    CHECK(r.send_put == *pos(old.send_page, 8) && r.recv_put == *pos(old.recv_page, 8));
    CHECK(host_frees == 1 && live_count() == 0 && host_alive && host_vgx_set);
    CHECK(trace(L"SessionFreeStopTrace") == (0xffffffff00000000ull | 0));
    CHECK(old.graphics_restart_blocked && old.rpc_poisoned);
    CHECK(trace(L"UnloadProofStatusTrace") == STATUS_SUCCESS && trace(L"UnloadRpcStatusTrace") == 0);
    for (int i = 0; i < POOL; ++i) CHECK(!freed[i]);
    {
        void *const send = old.send_page, *const recv = old.recv_page, *const message = old.message_page;
        for (int cycle = 0; cycle < 3; ++cycle) {
            const ULONG put = *pos(send, 8);
            CHECK(enable(&n) == STATUS_SUCCESS && working(&n));
            CHECK(trace(L"RingPreparePathTrace") == 4);
            CHECK(n.send_page == send && n.recv_page == recv && n.message_page == message);
            CHECK(trace(L"RingAdoptGuestInfoTrace") == HOST_VGX_ALREADY);
            CHECK(trace(L"RingAdoptSessionTrace") == 0);
            CHECK(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_DIRECT << 32));
            CHECK(trace(L"SessionFreeStartTrace") == ~0ull && trace(L"SessionResumeStatusTrace") == 0);
            CHECK(trace(L"RingAdoptSendPositionsTrace") == ((ULONGLONG)put << 32 | put));
            CHECK(reg(OSVGPU_RPC_SEND_PUT) == *pos(send, 8));
            CHECK(*pos(recv, 8) == *pos(recv, 12));        /* replies drained */
            run(&n, 5);
            fresh(&m, ID);                                    /* record not yet written */
            refuse(&m, OSVGPU_ADOPT_NO_RECORD);
            stop_and_remove(&n);
            CHECK(stored(ID) != NULL && stored(ID)->session_state == 0 && live_count() == 0);
            CHECK(stored(ID)->send_va == (uint64_t)(ULONG_PTR)send);
        }
        for (int i = 0; i < POOL; ++i) CHECK(!freed[i]);
        CHECK(host_send_pfn == pfn_of(send) && host_recv_pfn == pfn_of(recv));
    }
    puts("free at stop: three disable/enable cycles reach a working start");

    /* The free at stop refused: the start frees first, then allocates. */
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    host_free_forms = 0; stop_and_remove(&old);
    CHECK(stored(ID) != NULL && stored(ID)->session_state == HOST_BAD_PARENT && live_count() == 3);
    CHECK(trace(L"SessionFreeStopTrace") == ((ULONGLONG)HOST_BAD_PARENT << 32 | HOST_BAD_PARENT));
    CHECK(trace(L"UnloadRpcStatusTrace") == (ULONG)STATUS_UNSUCCESSFUL);
    host_free_forms = 1;
    for (int cycle = 0; cycle < 3; ++cycle) {
        CHECK(enable(&n) == STATUS_SUCCESS && working(&n));
        CHECK(trace(L"RingAdoptSessionTrace") == (cycle ? 0 : HOST_BAD_PARENT));
        if (cycle == 0) {
            CHECK(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_FREED_AT_START << 32));
            CHECK(trace(L"SessionFreeStartTrace") == (0xffffffff00000000ull | 0));
        }
        stop_and_remove(&n); CHECK(stored(ID) != NULL);
    }
    puts("free refused at stop: the start frees, three cycles");

    /* A refusal at stop leaves the session live. At start only the second
     * parent form is accepted. */
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    host_free_forms = 0; stop_and_remove(&old); host_free_forms = 2;
    CHECK(enable(&n) == STATUS_SUCCESS && working(&n));
    CHECK(trace(L"SessionFreeStartTrace") == ((ULONGLONG)0 << 32 | HOST_BAD_PARENT));
    CHECK(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_FREED_AT_START << 32));
    stop_and_remove(&n);
    CHECK(trace(L"SessionFreeStopTrace") == ((ULONGLONG)0 << 32 | HOST_BAD_PARENT));
    CHECK(stored(ID)->session_state == 0);
    CHECK(enable(&n) == STATUS_SUCCESS && working(&n));
    puts("old session freed at start; parent = client form used when parent 0 is refused");

    /* The stop's free acknowledged but the client still there: the duplicate
     * ALLOC_ROOT makes the start free once more and retry. */
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    host_free_ignored = 1; stop_and_remove(&old);
    CHECK(stored(ID)->session_state == 0 && live(ROOT));
    CHECK(enable(&n) == STATUS_SUCCESS && working(&n));
    CHECK(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_RETRIED << 32));
    CHECK(trace(L"SessionFreeStartTrace") == (0xffffffff00000000ull | 0));
    puts("duplicate root after a reported free: freed again and retried once");

    /* The host refuses every client free: the start ends at ALLOC_ROOT with
     * the duplicate, the channel stays sane, nothing is retried twice. */
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    host_free_forms = 0; stop_and_remove(&old);
    {
        const int frees = host_frees;
        CHECK(enable(&n) == STATUS_UNSUCCESSFUL && !n.rpc_poisoned && n.object_stage == 0);
        CHECK(host_frees == frees + 2);
        CHECK(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_FREED_AT_START << 32 | HOST_DUPLICATE));
        CHECK(trace(L"SessionFreeStartTrace") == ((ULONGLONG)HOST_BAD_PARENT << 32 | HOST_BAD_PARENT));
        CHECK(trace(L"SessionFreeStartStatusTrace") == (ULONG)STATUS_UNSUCCESSFUL);
        CHECK(trace(L"SessionResumeStatusTrace") == (ULONG)STATUS_UNSUCCESSFUL);
        CHECK(live_count() == 3);
    }
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    host_free_ignored = 1; stop_and_remove(&old); host_free_forms = 0;
    CHECK(enable(&n) == STATUS_UNSUCCESSFUL && !n.rpc_poisoned);
    CHECK(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_RETRIED << 32 | HOST_DUPLICATE));
    puts("client free refused everywhere: start fails at ALLOC_ROOT, traced");

    /* After an accepted function 47 the host ignores the old rings: the
     * guest side adopts, message 1 gets no reply, the start times out. */
    stopped(&old);
    { uint32_t msg[64] = {0}; msg[3] = OSVGPU_FN_UNLOADING_GUEST_DRIVER; CHECK(host_handle(msg) == 0); }
    CHECK(enable(&n) == STATUS_IO_TIMEOUT && n.rpc_poisoned && !n.guest_info_complete);
    CHECK(trace(L"RingAdoptGuestInfoTrace") == OSVGPU_RPC_RESULT_PENDING);
    CHECK(trace(L"SessionResumeTrace") == ~0ull);
    puts("after an unload the adopted rings get no reply, as natively");

    /* No reply to a free: the channel is poisoned and no record is left. */
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    host_drop_next = 1; stop_and_remove(&old);
    CHECK(stored(ID) == NULL && old.rpc_poisoned && old.graphics_restart_blocked);
    CHECK(trace(L"SessionFreeStopTrace") == ~0ull && trace(L"UnloadProofStatusTrace") != STATUS_SUCCESS);
    stopped(&old); host_drop_next = 1;
    CHECK(enable(&n) == STATUS_DEVICE_PROTOCOL_ERROR);   /* stop freed: ALLOC_ROOT direct */
    CHECK(n.rpc_poisoned && trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_DIRECT << 32 | OSVGPU_RPC_RESULT_PENDING));
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    host_free_forms = 0; stop_and_remove(&old); host_drop_next = 1;
    CHECK(enable(&n) == STATUS_DEVICE_PROTOCOL_ERROR && n.rpc_poisoned && live(ROOT));
    CHECK(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_FREED_AT_START << 32 | OSVGPU_RPC_RESULT_PENDING));
    CHECK(trace(L"SessionFreeStartTrace") == ~0ull);
    /* Keep the original request on a transport failure. */
    CHECK(*(ULONG *)((PUCHAR)n.message_page + 12) == OSVGPU_FN_FREE);
    puts("a lost free reply poisons and records nothing");

    /* Missing record: refused. */
    stopped(&old); delete_record(); fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_NO_RECORD);
    puts("missing record refused");

    /* Consumed once: a second start in the same boot finds nothing. */
    stopped(&old); fresh(&n, ID); CHECK(osvgpu_wddm_prepare_rings(&n) == STATUS_SUCCESS);
    fresh(&m, ID); refuse(&m, OSVGPU_ADOPT_NO_RECORD);
    puts("record consumed once");

    /* Wrong instance: refused, and the other instance's record stays. */
    stopped(&old); fresh(&n, OTHER);
    refuse(&n, OSVGPU_ADOPT_NO_RECORD); CHECK(stored(ID) != NULL);
    puts("wrong instance refused");

    /* Stale: a record from an earlier pair of pages. */
    stopped(&old); r = *stored(ID);
    r.send_pfn = old.recv_pfn + 2; put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_DESCRIPTORS); CHECK(stored(ID) == NULL);
    stopped(&old); r = *stored(ID);
    r.recv_pfn = old.recv_pfn + 2; put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_DESCRIPTORS);
    puts("stale record refused and deleted");

    /* Mismatched PFNs: a kept mapping that no longer maps its page. */
    for (int which = 0; which < 3; ++which) {
        stopped(&old);
        void *const p = which == 0 ? old.send_page : which == 1 ? old.recv_page : old.message_page;
        pfn_shift[page_index(p)] = 7; fresh(&n, ID);
        refuse(&n, OSVGPU_ADOPT_MAPPING);
    }
    for (int which = 0; which < 3; ++which) {
        stopped(&old); r = *stored(ID);
        if (which == 0) r.message_pfn = r.send_pfn + 9;
        if (which == 1) r.message_va += PAGE_SIZE;
        if (which == 2) r.send_va = 0x10000;                 /* not a kernel address */
        put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
        refuse(&n, OSVGPU_ADOPT_MAPPING);
    }
    stopped(&old); mapped[page_index(old.message_page)] = 0; fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_MAPPING);
    puts("mismatched PFNs and mappings refused");

    /* Coherent VA and PFN naming an unrelated page still fail. */
    stopped(&old); r = *stored(ID);
    void *unrelated = osvgpu_wddm_alloc_page();
    r.message_va = (uint64_t)(ULONG_PTR)unrelated;
    r.message_pfn = pfn_of(unrelated);
    put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_MESSAGE_ENTRY);
    CHECK(*(ULONG *)unrelated == 0x5a5a5a5au);

    /* Each dynamic field has a live check, even for an in-range position. */
    for (int which = 0; which < 4; ++which) {
        stopped(&old); r = *stored(ID);
        if (which == 0) r.send_put = osvgpu_ring_advance_put(r.send_put);
        if (which == 1) r.recv_put = osvgpu_ring_advance_put(r.recv_put);
        if (which == 2) ++r.rpc_sequence;
        if (which == 3) ++r.session_state;
        put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
        refuse(&n, which < 2 ? OSVGPU_ADOPT_POSITIONS : OSVGPU_ADOPT_FREE_REPLY);
    }

    /* Positions: out of range, unaligned, or not at rest. */
    for (int which = 0; which < 5; ++which) {
        stopped(&old);
        if (which == 0) *pos(old.send_page, 8) = *pos(old.send_page, 12) = OSVGPU_RING_BYTES;
        if (which == 1) *pos(old.send_page, 8) = *pos(old.send_page, 12) = 0x2a4;
        if (which == 2) *pos(old.send_page, 12) = osvgpu_ring_advance_put(*pos(old.send_page, 12));
        if (which == 3) *pos(old.recv_page, 8) = osvgpu_ring_advance_put(*pos(old.recv_page, 8));
        if (which == 4) *pos(old.recv_page, 8) = *pos(old.recv_page, 12) = 0xffffffffu;
        fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_POSITIONS);
    }
    puts("out-of-range and busy positions refused");

    /* Malformed records, and records of the retired arms A and B. */
    for (int which = 0; which < 7; ++which) {
        stopped(&old); r = *stored(ID);
        ULONG type = REG_BINARY, len = sizeof(r);
        if (which == 0) r.version = 2;                       /* arm A or B media */
        if (which == 1) r.flags = 1;                         /* arm A: after function 47 */
        if (which == 2) r.flags = 2;                         /* arm B */
        if (which == 3) type = REG_QWORD;
        if (which == 4) len = 24;                            /* a #197 proof */
        if (which == 5) r.recv_pfn = r.send_pfn;
        if (which == 6) r.message_pfn = 0;
        put_value(ID, type, &r, len); fresh(&n, ID);
        refuse(&n, OSVGPU_ADOPT_BAD_RECORD); CHECK(stored(ID) == NULL);
    }
    stopped(&old); delete_override = STATUS_ACCESS_DENIED; fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_NO_RECORD); delete_override = 0;
    puts("malformed, retired-arm and undeletable records refused");

    /* Warm reboot: the host keeps its descriptors, Windows drops the volatile
     * hive and every mapping; the pages may be reused. */
    stopped(&old);
    delete_record(); memset(mapped, 0, sizeof(mapped));
    memset(allocated, 0, sizeof(allocated));
    fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_NO_RECORD);
    /* Even a record that survived could not adopt: its mappings are gone. */
    stopped(&old); r = *stored(ID);
    memset(mapped, 0, sizeof(mapped)); memset(allocated, 0, sizeof(allocated));
    (void)osvgpu_wddm_alloc_page(); (void)osvgpu_wddm_alloc_page();
    pfn_shift[0] = pfn_shift[1] = 0x100;                       /* reused for other memory */
    fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_MAPPING);
    puts("warm reboot never adopts");

    /* A cold start also consumes a leftover record, and frees nothing. */
    reset_world(); put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
    CHECK(start(&n) == STATUS_SUCCESS && stored(ID) == NULL && !n.rings_adopted && host_frees == 0);
    puts("cold start deletes a leftover record");

    /* Upgrade across an incompatible format in both directions. The first
     * 72 bytes of v4 deliberately preserve the v3 field layout. */
    stopped(&old); r = *stored(ID);
    CHECK(!v3_reader_accepts());                              /* new writer, old reader */
    r.version = 3;
    put_value(ID, REG_BINARY, &r, offsetof(osvgpu_wddm_adopt_record, layout));
    CHECK(v3_reader_accepts());
    fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_BAD_RECORD);          /* old writer, new reader */
    CHECK(stored(ID) == NULL);
    stopped(&old); r = *stored(ID); ++r.version;                /* unknown future version */
    put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_BAD_RECORD);
    stopped(&old); r = *stored(ID); ++r.layout.entry_bytes;     /* known version, wrong ABI */
    put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_BAD_RECORD);
    puts("both incompatible version directions and a layout mismatch refused");

    /* Context: elevated IRQL, no instance ID, truncated BAR. */
    stopped(&old); raised = 1; fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_CONTEXT); raised = 0;
    CHECK(stored(ID) != NULL);
    fresh(&n, L""); n.source_identity_chars = 0; refuse(&n, OSVGPU_ADOPT_CONTEXT);
    fresh(&n, ID); n.bar0_length = OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_HI + 3;
    CHECK(osvgpu_wddm_prepare_rings(&n) == STATUS_DEVICE_CONFIGURATION_ERROR && stored(ID) != NULL);
    puts("context checks refuse");

    /* Stop drains under rpc_mutex and keeps ordinary exchanges out on both
     * sides of the FREE, including an exchange without escape_mutex. */
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    interleaved = &old; interleave_attempts = 0; after_unlock = interleave_rpc;
    stop_and_remove(&old);
    after_unlock = NULL;
    CHECK(interleave_attempts == 2 && stored(ID) != NULL && host_frees == 1);
    CHECK(enable(&n) == STATUS_SUCCESS);
    puts("ordinary RPC rejected before and immediately after the stop FREE");

    /* Card #601: a host that refuses the GR windows, or a blob that fails
     * the checks, starts the adapter without geometry; NVIDIA's record and
     * GR controls are then refused, not answered with zeros. */
#if OSVGPU_WDDM_NVUMD_GEOMETRY
    reset_world(); host_gr_refused = 1; fresh(&old, ID);
    CHECK(start(&old) == STATUS_SUCCESS && working(&old) && !old.nvumd_geometry_valid);
    CHECK(trace(L"NvUmdGeometryTrace") == ((ULONGLONG)(ULONG)STATUS_UNSUCCESSFUL << 32 | 0xff));
    CHECK(nvumd_record(&old) == STATUS_NOT_SUPPORTED);
    CHECK(nvumd_tpc_info(&old, 0) == STATUS_INVALID_PARAMETER);
    old.rpc_poisoned = TRUE; stop_and_remove(&old);
    reset_world(); host_gr_blob[OSVGPU_GR_STATIC_FS_MASKS_OFFSET] = 0; fresh(&old, ID);
    CHECK(start(&old) == STATUS_SUCCESS && working(&old) && !old.nvumd_geometry_valid);
    CHECK(trace(L"NvUmdGeometryTrace") == 6);
    CHECK(nvumd_record(&old) == STATUS_NOT_SUPPORTED);
    old.rpc_poisoned = TRUE; stop_and_remove(&old);
    puts("no host geometry: NVIDIA record and GR controls refused");

    /* No reply to function 156, or a reply of the wrong length: the
     * transport is poisoned and Start fails, as for any StartDevice call. */
    reset_world(); host_gr_fault = 1; fresh(&old, ID);
    CHECK(start(&old) == STATUS_DEVICE_PROTOCOL_ERROR && old.rpc_poisoned);
    CHECK(old.object_stage == 3 && !old.nvumd_geometry_valid);
    CHECK(old.rpc_failure.function == OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO);
    stop_and_remove(&old);
    reset_world(); host_gr_fault = 2; fresh(&old, ID);
    CHECK(start(&old) == STATUS_DEVICE_PROTOCOL_ERROR && old.rpc_poisoned);
    CHECK(old.object_stage == 3 && !old.nvumd_geometry_valid);
    CHECK(old.rpc_failure.function == OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO);
    stop_and_remove(&old);
    puts("function 156 without a matching reply fails Start (geometry build)");
#endif

    /* Stop: no free and no record unless the rings are intact. */
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    old.rpc_poisoned = TRUE; stop_and_remove(&old);
    CHECK(stored(ID) == NULL && host_frees == 0 && live(ROOT));
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_LO) / 4] ^= 0x1000; stop_and_remove(&old);
    CHECK(stored(ID) == NULL && host_frees == 0);
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    fake_fault_always(FAKE_FAULT_REGISTRY_OPEN); stop_and_remove(&old);
    CHECK(host_frees == 0 && !old.graphics_restart_blocked);
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    rpc_changes_descriptors = 1; stop_and_remove(&old); CHECK(stored(ID) == NULL && old.rpc_poisoned);
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    rpc_leaves_reply = 1; stop_and_remove(&old); CHECK(stored(ID) == NULL);
    /* A stale record of this instance is removed before anything else. */
    reset_world(); fresh(&old, ID); CHECK(start(&old) == STATUS_SUCCESS);
    put_value(ID, REG_BINARY, &r, sizeof(r)); old.rpc_poisoned = TRUE;
    stop_and_remove(&old); CHECK(stored(ID) == NULL);
    puts("stop frees and records only with intact rings at rest");

    /* Populate every adapter-owned slot using the real registration
     * exchange. The allocator asserts that the host dropped its reference
     * before freeing a page and can return pages to subsequent starts. */
    stopped(&old);
    const unsigned baseline = guest_pages();
    CHECK(baseline == 3);
    for (unsigned cycle = 0; cycle < 50; ++cycle) {
        CHECK(enable(&n) == STATUS_SUCCESS && working(&n));
        allocate_session_pages(&n);
        CHECK(guest_pages() == baseline + 15);
        stop_and_remove(&n);
        CHECK(guest_pages() == baseline && live_count() == 0);
        CHECK(trace(L"SessionPagesReleasedTrace") == 15);
    }
    CHECK(enable(&n) == STATUS_SUCCESS);
    allocate_session_pages(&n);
    host_free_forms = 0; stop_and_remove(&n);
    CHECK(guest_pages() == baseline + 15 && live(ROOT));
    puts("50 cycles return to the three-page baseline; a refused FREE retains live pages");

    CHECK(fake_locks_held() == 0 && !fake_registry_open_handles() && !fast_held);
    fake_reset();
    puts("same-boot adopt arm C passed");
}

int main(int argc, char **argv)
{
    /* Each build reports its own suite: the gate refuses a suite name twice. */
#if OSVGPU_WDDM_NVUMD_GEOMETRY
#define ADOPT_SUITE "test_wddm_same_boot_adopt_geometry"
#else
#define ADOPT_SUITE "test_wddm_same_boot_adopt"
#endif
    const ctest_case cases[] = {{ADOPT_SUITE, test_wddm_same_boot_adopt, 20}};
    return ctest_main(ADOPT_SUITE, cases, sizeof(cases) / sizeof(*cases),
                      argc, argv);
}
