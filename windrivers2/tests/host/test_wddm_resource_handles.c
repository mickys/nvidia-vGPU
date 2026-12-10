/* SPDX-License-Identifier: MIT */
/* The miniport's resource handle allocator, run unmodified against the fake
 * kernel far past the 16-bit handle space (card PT-37; the C port of
 * tests/test_wddm_resource_handles.py).
 *
 * The driver is the real src/kmd/wddm.c, included whole so that its static
 * functions are reachable, built with the default build's feature defines.
 * Allocation and free go through the real RPC path: the message encoders in
 * src/wire.c, the retained send ring, the BAR0 doorbell, the reply wait and
 * acknowledgement. The fake host below sits behind that doorbell; it keeps one
 * live bit for each memory and virtual handle and fails the case when the
 * driver issues a handle it still holds. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmultichar"
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wmultichar"
#endif
/* Discovery's separate user-pointer escape path is outside this host fixture. */
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
#include <ntifs.h>
#ifndef wcscmp
static int fake_wide_compare(PCWSTR a, PCWSTR b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a - *b;
}
#define wcscmp fake_wide_compare
#endif
#define ZwFlushKey(key) STATUS_SUCCESS
#define STATUS_INVALID_USER_BUFFER ((NTSTATUS)0xc00000e8)
#define MM_HIGHEST_USER_ADDRESS 0x7ffffffeffffull
#define ProbeForRead(address, bytes, alignment) __builtin_trap()
#endif
#include "../../src/kmd/wddm.c"
#if defined(__clang__)
#pragma clang diagnostic pop
#else
#pragma GCC diagnostic pop
#endif

#include "fakewdk.h"
#include "ctest.h"

#include <dirent.h>
#include <regex.h>

/* RM function numbers and payload offsets, as the vGPU host reads them
 * (payload = message + 32). Written here independently of wire.h. */
#define RM_FN_ALLOC_MEMORY 4u
#define RM_FN_FREE 10u
#define RM_FN_MAP_MEMORY_DMA 14u
#define RM_FN_ALLOC_VIRTMEM 52u
#define RM_PAYLOAD 32u
#define RM_REFUSED 0x1fu /* any nonzero RM status */
#define RM_RESERVATION_BASE 0x100000000ull

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

/* ---- Fixed handles, read from include/osvgpu at run time ------------------ */
#define FIXED_MAX 256
typedef struct fixed_handle { char name[80]; uint32_t value; } fixed_handle;
static fixed_handle fixed[FIXED_MAX];
static size_t fixed_count;

/* Every "#define NAME 0xc1d3xxxx" or "#define NAME (0xc1d9xxxx" in the shared
 * headers: the two families resources allocate from (#339). */
static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void load_fixed_handles(void)
{
    regex_t define;
    char *names[512];
    size_t name_count = 0;
    DIR *dir = opendir(ctest_path("include/osvgpu"));
    if (!dir)
        ctest_fail("cannot list %s", ctest_path("include/osvgpu"));
    for (struct dirent *entry; (entry = readdir(dir));) {
        const size_t n = strlen(entry->d_name);
        if (n > 2 && !strcmp(entry->d_name + n - 2, ".h")) {
            CHECKF(name_count < sizeof(names) / sizeof(*names), "too many headers in include/osvgpu");
            names[name_count] = strdup(entry->d_name);
            CHECK(names[name_count] != NULL);
            ++name_count;
        }
    }
    closedir(dir);
    qsort(names, name_count, sizeof(*names), by_name);
    CHECK(!regcomp(&define, "^#define +([A-Za-z0-9_]+)[ \t]+\\(?(0xc1d[39][0-9a-fA-F]{4})",
                   REG_EXTENDED | REG_NEWLINE));
    fixed_count = 0;
    for (size_t f = 0; f < name_count; ++f) {
        char relative[sizeof("include/osvgpu/") + sizeof(((struct dirent *)0)->d_name)];
        snprintf(relative, sizeof(relative), "include/osvgpu/%s", names[f]);
        char *text = ctest_read_file(ctest_path(relative), NULL);
        regmatch_t m[3];
        for (const char *at = text; !regexec(&define, at, 3, m, at == text ? 0 : REG_NOTBOL);
             at += m[0].rm_eo) {
            CHECK(fixed_count < FIXED_MAX);
            fixed_handle *h = &fixed[fixed_count++];
            const size_t length = (size_t)(m[1].rm_eo - m[1].rm_so);
            CHECKF(length < sizeof(h->name), "fixed handle name exceeds storage");
            memcpy(h->name, at + m[1].rm_so, length);
            h->name[length] = 0;
            h->value = (uint32_t)strtoul(at + m[2].rm_so, NULL, 16);
        }
        free(text);
        free(names[f]);
    }
    regfree(&define);
}

/* ---- The fake vGPU host ----------------------------------------------------- */
typedef enum stage { STAGE_NONE, STAGE_MEMORY, STAGE_VIRTUAL, STAGE_MAP, STAGE_FREE } stage;
typedef struct host {
    uint8_t live_memory[0x10000], live_virtual[0x10000];
    unsigned live_objects, rpcs;
    stage fail_at;      /* refuse (or, with poison, never answer) this stage once */
    int fail_poisons;
} host;
static host *rm;
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
static struct {
    BOOLEAN active;
    unsigned memories, reservations, maps;
    ULONG handles[4];
    uint64_t first_pfn;
} chunks;
#endif

static uint8_t *live_bit(uint32_t handle)
{
    if ((handle & 0xffff0000u) == 0xc1d30000u)
        return &rm->live_memory[handle & 0xffffu];
    if ((handle & 0xffff0000u) == 0xc1d90000u)
        return &rm->live_virtual[handle & 0xffffu];
    ctest_fail("host got handle %08x outside the memory and virtual families", handle);
}

static fake_rm_action host_rpc(void *context, const fake_rm_request *request, ULONG *result)
{
    uint8_t *payload = request->message + RM_PAYLOAD;
    stage op;
    (void)context;
    ++rm->rpcs;
    switch (request->function) {
    case RM_FN_ALLOC_MEMORY: op = STAGE_MEMORY; break;
    case RM_FN_ALLOC_VIRTMEM: op = STAGE_VIRTUAL; break;
    case RM_FN_MAP_MEMORY_DMA: op = STAGE_MAP; break;
    case RM_FN_FREE: op = STAGE_FREE; break;
    default: ctest_fail("host got unexpected RM function %u", request->function);
    }
    if (op == rm->fail_at) {
        rm->fail_at = STAGE_NONE;
        if (rm->fail_poisons)
            return FAKE_RM_NO_REPLY; /* the driver cannot know what the host did */
        *result = RM_REFUSED;
        return FAKE_RM_REPLY;
    }
    *result = 0;
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
    if (chunks.active) {
        const ULONG pages = 16384;
        const uint64_t bytes = (uint64_t)pages * PAGE_SIZE;
        if (op == STAGE_MEMORY) {
            CHECK(chunks.memories < 4 && rd64(payload + 0x20) == bytes);
            CHECK(rd32(payload + 0x28) == pages && rd32(payload + 0x30) == (32u << 16 | 1));
            chunks.handles[chunks.memories] = rd32(payload + 8);
            for (unsigned i = 0; i < 32; ++i) {
                const uint64_t *table = (void *)(uintptr_t)(rd64(payload + 0x38 + 8*i) << 12);
                if (!chunks.memories && !i)
                    chunks.first_pfn = table[0];
                for (unsigned j = 0; j < 512; ++j)
                    CHECK(table[j] == chunks.first_pfn + chunks.memories * pages + i*512 + j);
            }
            ++chunks.memories;
        } else if (op == STAGE_VIRTUAL) {
            CHECK(rd64(payload + 0x30) == 4 * bytes);
            ++chunks.reservations;
        } else if (op == STAGE_MAP) {
            CHECK(chunks.maps < 4 && rd32(payload + 12) == chunks.handles[chunks.maps]);
            CHECK(rd64(payload + 0x10) == 0 && rd64(payload + 0x18) == bytes);
            CHECK(rd64(payload + 0x28) == RM_RESERVATION_BASE + chunks.maps * bytes);
            ++chunks.maps;
        }
    }
#endif
    switch (op) {
    case STAGE_MEMORY:
    case STAGE_VIRTUAL: {
        const uint32_t handle = rd32(payload + (op == STAGE_MEMORY ? 0x08 : 0x0c));
        uint8_t *bit = live_bit(handle);
        if (*bit)
            ctest_fail("handle %08x issued while the host still holds it", handle);
        *bit = 1;
        ++rm->live_objects;
        if (op == STAGE_VIRTUAL)
            wr64(payload + 0x40, RM_RESERVATION_BASE);
        break;
    }
    case STAGE_MAP: {
        const uint32_t dma = rd32(payload + 0x08), memory = rd32(payload + 0x0c);
        if (!*live_bit(dma) || !*live_bit(memory))
            ctest_fail("map of %08x into %08x, which the host does not hold", memory, dma);
        (void)rd64(payload + 0x28); /* the reply echoes dma_offset in place */
        break;
    }
    default: {
        const uint32_t handle = rd32(payload + 0x08);
        uint8_t *bit = live_bit(handle);
        if (!*bit)
            ctest_fail("free of %08x, which the host does not hold", handle);
        *bit = 0;
        --rm->live_objects;
        break;
    }
    }
    return FAKE_RM_REPLY;
}

/* ---- Driver state ---------------------------------------------------------- */
static fake_rm_device device;
static PMDL backing;

static osvgpu_wddm_adapter *new_adapter(void)
{
    osvgpu_wddm_adapter *adapter = calloc(1, sizeof(*adapter));
    CHECK(adapter != NULL);
    adapter->bar0 = device.bar0;
    adapter->bar0_length = (ULONG)device.bar0_bytes;
    adapter->send_page = device.send_page;
    adapter->recv_page = device.recv_page;
    adapter->message_page = device.message_page;
    ExInitializeFastMutex(&adapter->rpc_mutex);
    KeInitializeSpinLock(&adapter->graphics_submit_lock);
    return adapter;
}

/* A fresh host, holding every fixed handle as live channels would, and one
 * page of backing that every allocation describes. */
static void on_fatal(const char *message) { ctest_fail("fake kernel: %s", message); }

static osvgpu_wddm_adapter *setup(void)
{
    static host the_host;
    PHYSICAL_ADDRESS low = {0}, high = {.QuadPart = -1}, skip = {0};
    fake_reset();
    fake_fatal_hook = on_fatal;
    memset(&the_host, 0, sizeof(the_host));
    rm = &the_host;
    load_fixed_handles();
    CHECK(fixed_count > 0);
    for (size_t i = 0; i < fixed_count; ++i)
        *live_bit(fixed[i].value) = 1;
    fake_rm_attach(&device, host_rpc, NULL);
    backing = MmAllocatePagesForMdlEx(low, high, skip, PAGE_SIZE, MmCached, 0);
    CHECK(backing != NULL);
    return new_adapter();
}

static void teardown(osvgpu_wddm_adapter *adapter)
{
    free(adapter);
    MmFreePagesFromMdl(backing);
    ExFreePool(backing);
    backing = NULL;
    fake_rm_detach(&device);
    CHECK(fake_contiguous_live() == 0 && fake_mdl_live() == 0 && fake_pool_live() == 0);
}

static void fresh(osvgpu_wddm_allocation *a)
{
    memset(a, 0, sizeof(*a));
    a->backing_mdl = backing;
    a->page_count = 1;
    a->desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    a->desc.allocation_bytes = PAGE_SIZE;
}

static unsigned held(const osvgpu_wddm_adapter *adapter)
{
    unsigned count = 0;
    for (size_t i = 0; i < RTL_NUMBER_OF(adapter->resource_handles.used); ++i)
        count += (unsigned)__builtin_popcount((uint32_t)adapter->resource_handles.used[i]);
    return count;
}

/* GPU address history: events recorded since *seen, by operation, and the
 * address of the newest one. */
typedef struct va_count { unsigned mapped, freed; ULONGLONG last_va; } va_count;
static va_count va_since(const osvgpu_wddm_adapter *adapter, ULONG64 *seen)
{
    va_count count = {0, 0, 0};
    const osvgpu_wddm_va_history *history = &adapter->va_history;
    if (history->total - *seen > OSVGPU_VA_HISTORY_RECORDS)
        ctest_fail("%llu address events between two checks; the ring keeps %u",
                   (unsigned long long)(history->total - *seen), OSVGPU_VA_HISTORY_RECORDS);
    for (; *seen < history->total; ++*seen) {
        const osvgpu_wddm_va_record *record =
            &history->records[*seen % OSVGPU_VA_HISTORY_RECORDS];
        if (record->operation == OSVGPU_VA_MAPPED)
            ++count.mapped;
        else if (record->operation == OSVGPU_VA_FREE)
            ++count.freed;
        else
            ctest_fail("address record with operation %u", record->operation);
        count.last_va = record->va;
    }
    return count;
}

/* ---- Cases ------------------------------------------------------------------- */

/* Each fixed handle of the two families is distinct and asserted at or below
 * the runtime base in wddm.c. */
static void test_fixed_handles_asserted(void)
{
    char *kmd = ctest_read_file(ctest_path("src/kmd/wddm.c"), NULL);
    load_fixed_handles();
    CHECK(fixed_count > 0);
    for (size_t i = 0; i < fixed_count; ++i) {
        char line[160];
        for (size_t j = 0; j < i; ++j)
            CHECKF(fixed[i].value != fixed[j].value, "%.79s and %.79s are both %08x",
                   fixed[i].name, fixed[j].name, fixed[i].value);
        snprintf(line, sizeof(line), "\nOSVGPU_ASSERT_FIXED_HANDLE(%.79s);\n", fixed[i].name);
        CHECKF(strstr(kmd, line) != NULL, "no C_ASSERT for %.79s", fixed[i].name);
    }
    free(kmd);
}

/* Strip C block and line comments using the same lexical scan as Python. */
static void strip_comments(char *code)
{
    char *out = code;
    for (const char *in = code; *in;) {
        if (in[0] == '/' && in[1] == '*') {
            const char *end = strstr(in + 2, "*/");
            in = end ? end + 2 : in + strlen(in);
        } else if (in[0] == '/' && in[1] == '/') {
            while (*in && *in != '\n')
                ++in;
        } else {
            *out++ = *in++;
        }
    }
    *out = 0;
}

/* The mapping code names no fixed handle of the two families as a bare
 * number: only the family bases 0xc1d30000 and 0xc1d90000 appear. */
static void test_no_bare_fixed_handles(void)
{
    char *names[256];
    size_t count = 0;
    regex_t literal;
    names[count++] = strdup("wddm.c");
    CHECK(names[0] != NULL);
    DIR *dir = opendir(ctest_path("src/kmd"));
    if (!dir)
        ctest_fail("cannot list %s", ctest_path("src/kmd"));
    for (struct dirent *entry; (entry = readdir(dir));)
        if (!strncmp(entry->d_name, "osvgpu_wddm_", 12)) {
            CHECKF(count < sizeof(names) / sizeof(*names), "too many WDDM source files in src/kmd");
            names[count] = strdup(entry->d_name);
            CHECK(names[count] != NULL);
            ++count;
        }
    closedir(dir);
    qsort(names + 1, count - 1, sizeof(*names), by_name);
    CHECK(count > 1);
    CHECK(!regcomp(&literal, "0xc1d[39][0-9a-fA-F]{4}", REG_EXTENDED));
    for (size_t f = 0; f < count; ++f) {
        char relative[300];
        snprintf(relative, sizeof(relative), "src/kmd/%s", names[f]);
        char *code = ctest_read_file(ctest_path(relative), NULL);
        regmatch_t m[1];
        strip_comments(code);
        for (const char *at = code; !regexec(&literal, at, 1, m, 0); at += m[0].rm_eo) {
            const int n = (int)(m[0].rm_eo - m[0].rm_so);
            CHECKF(!strncmp(at + m[0].rm_so, "0xc1d30000", 10) ||
                   !strncmp(at + m[0].rm_so, "0xc1d90000", 10),
                   "%s names %.*s without a define", names[f], n, at + m[0].rm_so);
        }
        free(code);
        free(names[f]);
    }
    regfree(&literal);
}

/* Churn: three times the handle space, with one long-lived allocation. */
static void test_churn_past_handle_space(void)
{
    osvgpu_wddm_adapter *adapter = setup();
    static osvgpu_wddm_allocation one, kept;
    ULONG64 seen = 0;
    va_count va;

    fresh(&kept);
    CHECK(osvgpu_wddm_allocate_gpu_backing(adapter, &kept) == STATUS_SUCCESS);
    va = va_since(adapter, &seen);
    CHECK(va.mapped == 1 && va.freed == 0 && kept.gpu_virtual_address &&
          va.last_va == kept.gpu_virtual_address);
    unsigned mapped = 1, freed = 0;
    ULONGLONG serial = kept.serial;
    for (unsigned i = 0; i < 200000u; ++i) {
        fresh(&one);
        const NTSTATUS status = osvgpu_wddm_allocate_gpu_backing(adapter, &one);
        CHECKF(status == STATUS_SUCCESS, "allocation %u failed (%08x)", i + 2u, (unsigned)status);
        CHECK(one.serial > serial && one.memory_handle != kept.memory_handle);
        serial = one.serial;
        CHECK(osvgpu_wddm_free_gpu_backing(adapter, &one) == STATUS_SUCCESS);
        CHECK(!one.handle_suffix);
        va = va_since(adapter, &seen);
        mapped += va.mapped;
        freed += va.freed;
    }
    const ULONGLONG kept_address = kept.gpu_virtual_address;
    CHECK(osvgpu_wddm_free_gpu_backing(adapter, &kept) == STATUS_SUCCESS);
    CHECK(!held(adapter) && !rm->live_objects);
    va = va_since(adapter, &seen);
    mapped += va.mapped;
    freed += va.freed;
    /* One free record, taken while the address was still there. */
    CHECKF(mapped == 200001u && freed == 200001u, "%u mapped, %u freed", mapped, freed);
    CHECK(va.last_va == kept_address);
    CHECK(fake_locks_held() == 0 && fake_irql() == PASSIVE_LEVEL);
    teardown(adapter);
}

/* The limit is on live allocations, not on allocations made. */
static void test_limit_on_live_allocations(void)
{
    osvgpu_wddm_adapter *adapter = setup();
    osvgpu_wddm_allocation *all = calloc(OSVGPU_RUNTIME_RESOURCE_HANDLES, sizeof(*all));
    static osvgpu_wddm_allocation one;
    CHECK(all != NULL);
    for (unsigned i = 0; i < OSVGPU_RUNTIME_RESOURCE_HANDLES; ++i) {
        fresh(&all[i]);
        CHECKF(osvgpu_wddm_allocate_gpu_backing(adapter, &all[i]) == STATUS_SUCCESS,
               "allocation %u", i);
    }
    fresh(&one);
    const unsigned before = rm->rpcs;
    CHECK(osvgpu_wddm_allocate_gpu_backing(adapter, &one) == STATUS_INSUFFICIENT_RESOURCES);
    CHECK(rm->rpcs == before && !one.handle_suffix);
    const ULONG freed = all[1000].handle_suffix;
    CHECK(osvgpu_wddm_free_gpu_backing(adapter, &all[1000]) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_allocate_gpu_backing(adapter, &one) == STATUS_SUCCESS &&
          one.handle_suffix == freed);
    CHECK(osvgpu_wddm_free_gpu_backing(adapter, &one) == STATUS_SUCCESS);
    for (unsigned i = 0; i < OSVGPU_RUNTIME_RESOURCE_HANDLES; ++i)
        CHECKF(osvgpu_wddm_free_gpu_backing(adapter, &all[i]) == STATUS_SUCCESS, "free %u", i);
    CHECK(!held(adapter) && !rm->live_objects);
    free(all);
    teardown(adapter);
}

/* A host that refuses any allocation step holds nothing after cleanup. */
static void test_refused_allocation_step_holds_nothing(void)
{
    osvgpu_wddm_adapter *adapter = setup();
    static osvgpu_wddm_allocation one;
    ULONG64 seen = 0;
    for (stage s = STAGE_MEMORY; s <= STAGE_MAP; ++s) {
        fresh(&one);
        rm->fail_at = s;
        CHECKF(osvgpu_wddm_allocate_gpu_backing(adapter, &one) != STATUS_SUCCESS, "stage %d", s);
        CHECKF(held(adapter) == 1u, "stage %d: %u suffixes held", s, held(adapter));
        CHECKF(osvgpu_wddm_free_gpu_backing(adapter, &one) == STATUS_SUCCESS, "stage %d", s);
        /* Never mapped, so no address to record on either side. */
        const va_count va = va_since(adapter, &seen);
        CHECKF(va.mapped == 0 && va.freed == 0, "stage %d: %u mapped, %u freed", s, va.mapped,
               va.freed);
        CHECKF(!held(adapter) && !rm->live_objects, "stage %d", s);
        CHECK(!adapter->rpc_poisoned);
    }
    teardown(adapter);
}

/* A refused free keeps the suffix until a later free succeeds. */
static void test_refused_free_keeps_suffix(void)
{
    osvgpu_wddm_adapter *adapter = setup();
    static osvgpu_wddm_allocation one;
    fresh(&one);
    CHECK(osvgpu_wddm_allocate_gpu_backing(adapter, &one) == STATUS_SUCCESS);
    rm->fail_at = STAGE_FREE;
    CHECK(osvgpu_wddm_free_gpu_backing(adapter, &one) != STATUS_SUCCESS);
    CHECK(held(adapter) == 1u && rm->live_objects == 2u);
    CHECK(osvgpu_wddm_free_gpu_backing(adapter, &one) == STATUS_SUCCESS);
    CHECK(!held(adapter) && !rm->live_objects);
    teardown(adapter);
}

/* An uncertain reply poisons the channel: the suffix is never reused. */
static void test_uncertain_reply_poisons_channel(void)
{
    static osvgpu_wddm_allocation one;
    for (stage s = STAGE_MEMORY; s <= STAGE_MAP; ++s) {
        osvgpu_wddm_adapter *lost = setup();
        fresh(&one);
        rm->fail_at = s;
        rm->fail_poisons = 1;
        CHECKF(osvgpu_wddm_allocate_gpu_backing(lost, &one) != STATUS_SUCCESS, "stage %d", s);
        CHECKF(lost->rpc_poisoned, "stage %d", s);
        CHECKF(osvgpu_wddm_free_gpu_backing(lost, &one) != STATUS_SUCCESS, "stage %d", s);
        CHECKF(held(lost) == 1u && one.handle_suffix, "stage %d", s);
        CHECKF(!fake_registry_value("RpcFailureTrace", NULL, NULL, 0, NULL),
               "stage %d: no RpcFailureTrace", s);
        teardown(lost);
    }
}

#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
static void test_cuvid_kind80(void)
{
    osvgpu_wddm_adapter *adapter = setup();
    ExInitializeFastMutex(&adapter->escape_mutex);
    ExInitializeFastMutex(&adapter->post.mutex);
    KeInitializeSpinLock(&adapter->vsync_lock);
    InitializeListHead(&adapter->allocations);
    /* c04 kind80cap, sequences 9 through 99, identical 590-byte inputs. */
    unsigned char desc[590] = {
        [0x000] = 0x41, [0x001] = 0x44, [0x002] = 0x56, [0x003] = 0x4e,
        [0x004] = 0x04, [0x006] = 0x01, [0x008] = 0x4e, [0x009] = 0x02,
        [0x00c] = 0x2a, [0x00d] = 0x2a, [0x00e] = 0x56, [0x00f] = 0x4e,
        [0x010] = 0x80, [0x014] = 0x04, [0x028] = 0x72, [0x031] = 0x10,
        [0x034] = 0x10, [0x06a] = 0x10, [0x06e] = 0x01, [0x072] = 0x02,
        [0x076] = 0x02, [0x07a] = 0x02, [0x08e] = 0x01, [0x09a] = 0x01,
        [0x0a0] = 0xf0, [0x0a1] = 0x7f, [0x0a2] = 0xff, [0x0b2] = 0x03,
        [0x0bb] = 0x10, [0x0be] = 0x10, [0x0c3] = 0x10, [0x0e6] = 0x01,
        [0x102] = 0x09, [0x107] = 0x10, [0x10c] = 0x01, [0x11a] = 0x09
    };
    ULONGLONG site = 0;
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = desc, .PrivateDriverDataSize = sizeof(desc)};
    DXGKARG_CREATEALLOCATION args = {.NumAllocations = 1, .pAllocationInfo = &info};
    CHECK(osvgpu_wddm_create_allocation(adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(!fake_registry_value("CreateAllocationKind80SiteTrace", NULL, &site, sizeof(site), NULL));
    CHECK(site == ((12369ull << 32) | (ULONG)STATUS_INVALID_PARAMETER));
    args.Flags.Resource = 1;
    CHECK(osvgpu_wddm_create_allocation(adapter, &args) == STATUS_SUCCESS);
    CHECK(info.hAllocation && info.Size == 0x100000);
    CHECK(!fake_registry_value("CreateAllocationKind80SiteTrace", NULL, &site, sizeof(site), NULL));
    CHECK(site == (12828ull << 32));
    CHECK(!fake_registry_value("CreateAllocationKind80FailureTrace", NULL, &site, sizeof(site), NULL));
    CHECK(site == ((12369ull << 32) | (ULONG)STATUS_INVALID_PARAMETER));
    DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &info.hAllocation,
        .hResource = args.hResource};
    destroy.Flags.DestroyResource = 1;
    CHECK(osvgpu_wddm_destroy_allocation(adapter, &destroy) == STATUS_SUCCESS);
    CHECK(!held(adapter) && !rm->live_objects);
    teardown(adapter);
}
#endif

static void test_nvdec_kind80(void)
{
    unsigned char desc[OSVGPU_NVUMD_ALLOC_DESC_BYTES] = {0};
    const ULONG header[] = {OSVGPU_NVUMD_SIGNATURE, OSVGPU_NVUMD_ALLOC_VERSION,
        sizeof(desc), OSVGPU_NVUMD_REQUEST_TAG, OSVGPU_NVUMD_ALLOC_KIND_PROVISIONAL_80};
    unsigned int kind;
    unsigned long long bytes;
    memcpy(desc, header, sizeof(header));
    desc[0x31] = 0x10; /* +0x30 = 4096, both u64 size fields zero */
    const BOOLEAN admitted = osvgpu_wddm_nvumd_alloc_admit(desc, &kind, &bytes);
    CHECK(admitted == ((OSVGPU_INTERNAL_NVDEC_KIND80 || OSVGPU_DIAGNOSTIC_NVESC_DISCOVER)
                       && OSVGPU_NVUMD_ALLOC_KIND80_609));
    if (admitted)
        CHECK(kind == 0x80 && bytes == 0x100000);
}

static void test_nvumd_256m_four_chunks(void)
{
    osvgpu_wddm_adapter *adapter = setup();
    ExInitializeFastMutex(&adapter->escape_mutex);
    ExInitializeFastMutex(&adapter->post.mutex);
    KeInitializeSpinLock(&adapter->vsync_lock);
    InitializeListHead(&adapter->allocations);
    unsigned char desc[OSVGPU_NVUMD_ALLOC_DESC_BYTES] = {0};
    const ULONG header[] = {OSVGPU_NVUMD_SIGNATURE, OSVGPU_NVUMD_ALLOC_VERSION,
        sizeof(desc), OSVGPU_NVUMD_REQUEST_TAG, OSVGPU_NVUMD_ALLOC_KIND_DEVICE};
    memcpy(desc, header, sizeof(header));
    const uint64_t bytes = 256ull << 20;
    wr64(desc + OSVGPU_NVUMD_ALLOC_SIZE_OFFSET, bytes);
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = desc, .PrivateDriverDataSize = sizeof(desc)};
    DXGKARG_CREATEALLOCATION args = {.NumAllocations = 1, .pAllocationInfo = &info};
    args.Flags.Resource = 1;
    chunks.active = TRUE;
    CHECK(osvgpu_wddm_create_allocation(adapter, &args) == STATUS_SUCCESS);
    CHECK(info.hAllocation && info.Size == bytes && chunks.memories == 4 &&
          chunks.reservations == 1 && chunks.maps == 4);
    DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &info.hAllocation,
        .hResource = args.hResource};
    destroy.Flags.DestroyResource = 1;
    CHECK(osvgpu_wddm_destroy_allocation(adapter, &destroy) == STATUS_SUCCESS);
    CHECK(!held(adapter) && !rm->live_objects);
    teardown(adapter);
}
#endif

static void test_segment_budget_groups(void)
{
    DXGK_QUERYSEGMENTIN4 input = {0};
    DXGK_QUERYSEGMENTOUT4 out = {0};
    DXGK_SEGMENTDESCRIPTOR4 segments[2];
    DXGKARG_QUERYADAPTERINFO query = {
        .Type = DXGKQAITYPE_QUERYSEGMENT4, .pInputData = &input,
        .InputDataSize = sizeof(input), .pOutputData = &out, .OutputDataSize = sizeof(out)
    };
    CHECK(osvgpu_wddm_query_adapter_info(NULL, &query) == STATUS_SUCCESS);
    CHECK(out.NbSegment == 2 && out.SegmentDescriptorStride == sizeof(segments[0]));
    memset(segments, 0xff, sizeof(segments));
    out.pSegmentDescriptor = (BYTE *)segments;
    CHECK(osvgpu_wddm_query_adapter_info(NULL, &query) == STATUS_SUCCESS);
    CHECK(out.NbSegment == 2 && out.PagingBufferSegmentId == OSVGPU_APERTURE_SEGMENT_ID);
    CHECK(out.PagingBufferSize >= PAGE_SIZE && out.PagingBufferPrivateDataSize == 0);
    for (unsigned i = 0; i < out.NbSegment; ++i) {
        CHECK(segments[i].Size > 0 && segments[i].Size % PAGE_SIZE == 0);
        CHECK(!segments[i].Flags.Agp && !segments[i].Flags.CpuVisible);
        CHECK(segments[i].CpuTranslatedAddress.QuadPart == 0);
        CHECK(!segments[i].Flags.PopulatedFromSystemMemory);
        CHECK(segments[i].CommitLimit <= segments[i].Size);
        if (OSVGPU_INTERNAL_NONLOCAL_BUDGET) {
            CHECK(segments[i].Flags.LocalBudgetGroup != segments[i].Flags.NonLocalBudgetGroup);
            CHECK(segments[i].CommitLimit > 0);
        }
    }
    CHECK(segments[0].Size == OSVGPU_APERTURE_SIZE);
    CHECK(segments[1].Size == OSVGPU_WDDM_FRAMEBUFFER_BYTES);
    CHECK(segments[1].CommitLimit == (OSVGPU_INTERNAL_NONLOCAL_BUDGET ? segments[1].Size : 0));
    CHECK(segments[0].Flags.Aperture && !segments[0].Flags.LocalBudgetGroup);
    CHECK(segments[0].Flags.NonLocalBudgetGroup == OSVGPU_INTERNAL_NONLOCAL_BUDGET);
    CHECK(segments[0].Size > 0 && segments[0].CommitLimit == segments[0].Size);
    CHECK(!segments[1].Flags.Aperture && !segments[1].Flags.NonLocalBudgetGroup);
    CHECK(segments[1].Flags.LocalBudgetGroup == OSVGPU_INTERNAL_NONLOCAL_BUDGET);
}

#if OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED
static void test_scoped_nvumd_failure(void)
{
    osvgpu_wddm_adapter *adapter = setup();
    ExInitializeFastMutex(&adapter->escape_mutex);
    ExInitializeFastMutex(&adapter->post.mutex);
    KeInitializeSpinLock(&adapter->vsync_lock);
    InitializeListHead(&adapter->allocations);
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = adapter,
        .guard_caller = PsGetCurrentProcess(), .trace_id = 1};
    adapter->nvumd_devices = &device;
    UCHAR desc[OSVGPU_NVUMD_ALLOC_DESC_BYTES] = {0};
    const ULONG header[] = {OSVGPU_NVUMD_SIGNATURE, OSVGPU_NVUMD_ALLOC_VERSION,
        sizeof(desc), OSVGPU_NVUMD_REQUEST_TAG, OSVGPU_NVUMD_ALLOC_KIND_DEVICE};
    memcpy(desc, header, sizeof(header));
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = desc, .PrivateDriverDataSize = sizeof(desc)};
    DXGKARG_CREATEALLOCATION args = {.NumAllocations = 1, .pAllocationInfo = &info};
    args.Flags.Resource = 1;
    wr64(desc + OSVGPU_NVUMD_ALLOC_SIZE_OFFSET, 2ull << 30);
    CHECK(osvgpu_wddm_create_allocation(adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(!device.allocation_refused && !rm->rpcs);
    wr64(desc + OSVGPU_NVUMD_ALLOC_SIZE_OFFSET, 64ull << 20);
    rm->fail_at = STAGE_MEMORY;
    CHECK(!NT_SUCCESS(osvgpu_wddm_create_allocation(adapter, &args)) && !device.allocation_refused);
    CHECK(osvgpu_wddm_create_allocation(adapter, &args) == STATUS_SUCCESS && info.Size == (64ull << 20));
    static osvgpu_wddm_process process;
    process.gpuva.ops = &osvgpu_wddm_gpuva_ops;
    process.virtual_channel = (osvgpu_wddm_compute_channel){
        .stage = OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE, .graphics_handle = 1, .work_token = 1,
#if OSVGPU_INTERNAL_COMPUTE_BIND
        .compute_bind = OSVGPU_VIRTUAL_COMPUTE_BOUND,
#endif
        .userd_page = desc, .push_page = desc, .gpfifo_page = desc};
    osvgpu_wddm_context context = {.magic = OSVGPU_WDDM_CONTEXT_MAGIC,
        .device = &device, .virtual_process = &process};
    ULONG packet[0x184 / 4 + 2] = {[0] = OSVGPU_NVUMD_SUBMIT_MAGIC,
        [1] = OSVGPU_NVUMD_SUBMIT_VERSION, [3] = 0x184, [0x184/4] = 0x1000,
        [0x184/4+1] = 1u << OSVGPU_GPFIFO_LENGTH_SHIFT};
    DXGKARG_SUBMITCOMMANDVIRTUAL submit = {.hContext = &context,
        .pDmaBufferPrivateData = packet, .DmaBufferPrivateDataSize = sizeof(packet),
        .DmaBufferUmdPrivateDataSize = sizeof(packet), .SubmissionFenceId = 2};
    submit.Flags.NullRendering = 1;
    adapter->graphics_accepting_submissions = TRUE;
    adapter->graphics_queue_count = 1; /* queue behind a busy head; Wine checks actual execution */
    CHECK(osvgpu_wddm_submit_command_virtual(adapter, &submit) == STATUS_SUCCESS &&
          adapter->graphics_queue_count == 2);
    adapter->graphics_queue_count = 0;
    DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &info.hAllocation};
    destroy.hResource = args.hResource;
    destroy.Flags.DestroyResource = 1;
    CHECK(osvgpu_wddm_destroy_allocation(adapter, &destroy) == STATUS_SUCCESS);
    args.hResource = NULL;
    rm->fail_at = STAGE_VIRTUAL;
    CHECK(!NT_SUCCESS(osvgpu_wddm_create_allocation(adapter, &args)) && device.allocation_refused);
    CHECK(osvgpu_wddm_submit_command_virtual(adapter, &submit) == STATUS_INVALID_PARAMETER &&
          adapter->gpuva_virtual_refusal == OSVGPU_VIRTUAL_REFUSE_GUARD);
    CHECK(!held(adapter) && !rm->live_objects);
    teardown(adapter);
}
#endif

static const ctest_case cases[] = {
    {"test_segment_budget_groups", test_segment_budget_groups, 0},
#if OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED
    {"test_scoped_nvumd_failure", test_scoped_nvumd_failure, 0},
#endif
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
    {"test_cuvid_kind80", test_cuvid_kind80, 0},
#endif
    {"test_nvdec_kind80", test_nvdec_kind80, 0},
    {"test_nvumd_256m_four_chunks", test_nvumd_256m_four_chunks, 0},
#endif
    {"test_fixed_handles_asserted", test_fixed_handles_asserted, 0},
    {"test_no_bare_fixed_handles", test_no_bare_fixed_handles, 0},
    {"test_churn_past_handle_space", test_churn_past_handle_space, 0},
    {"test_limit_on_live_allocations", test_limit_on_live_allocations, 0},
    {"test_refused_allocation_step_holds_nothing", test_refused_allocation_step_holds_nothing, 0},
    {"test_refused_free_keeps_suffix", test_refused_free_keeps_suffix, 0},
    {"test_uncertain_reply_poisons_channel", test_uncertain_reply_poisons_channel, 0},
};

int main(int argc, char **argv)
{
    return ctest_main("test_wddm_resource_handles", cases, RTL_NUMBER_OF(cases), argc, argv);
}
