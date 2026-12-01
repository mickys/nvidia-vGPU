/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/shader.h"

typedef void *HANDLE;
typedef int NTSTATUS;
#define APIENTRY
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_INSUFFICIENT_RESOURCES (-2)
#define POOL_FLAG_NON_PAGED 1
#define RtlCopyMemory memcpy
#define RtlZeroMemory(dst, size) memset(dst, 0, size)
#define CONTAINING_RECORD(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))

typedef struct list_entry {
    struct list_entry *Flink, *Blink;
} LIST_ENTRY;

typedef struct {
    LIST_ENTRY program_allocations;
    int escape_mutex;
} osvgpu_wddm_adapter;

typedef struct {
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    HANDLE hAllocation;
} DXGK_ALLOCATIONINFO;

typedef struct create_args {
    unsigned NumAllocations, PrivateDriverDataSize;
    DXGK_ALLOCATIONINFO *pAllocationInfo;
    HANDLE hResource;
    struct { unsigned Value; } Flags;
} *INOUT_PDXGKARG_CREATEALLOCATION;

typedef struct destroy_args {
    unsigned NumAllocations;
    const HANDLE *pAllocationList;
    HANDLE hResource;
    struct { unsigned DestroyResource; } Flags;
} const *IN_CONST_PDXGKARG_DESTROYALLOCATION;

static unsigned acquired, freed;
static int fail_pool;

static void *ExAllocatePool2(int flags, size_t bytes, uint32_t tag)
{
    assert(flags == POOL_FLAG_NON_PAGED && tag == 0x5047534fu);
    if (fail_pool)
        return NULL;
    void *p = malloc(bytes);
    assert(p);
    memset(p, 0x5a, bytes);
    ++acquired;
    return p;
}

static void ExFreePoolWithTag(void *p, uint32_t tag)
{
    assert(tag == 0x5047534fu);
    ++freed;
    free(p);
}

static void ExAcquireFastMutex(int *lock)
{
    assert(!*lock);
    *lock = 1;
}

static void ExReleaseFastMutex(int *lock)
{
    assert(*lock);
    *lock = 0;
}

/* wddm.c's release, which also writes a waiting failure record. */
static void osvgpu_wddm_escape_unlock(osvgpu_wddm_adapter *adapter)
{
    ExReleaseFastMutex(&adapter->escape_mutex);
}

static void InsertTailList(LIST_ENTRY *head, LIST_ENTRY *entry)
{
    entry->Flink = head;
    entry->Blink = head->Blink;
    head->Blink->Flink = entry;
    head->Blink = entry;
}

static void RemoveEntryList(LIST_ENTRY *entry)
{
    entry->Blink->Flink = entry->Flink;
    entry->Flink->Blink = entry->Blink;
}

#include "../src/kmd/osvgpu_wddm_program.inc"

struct program_input {
    const unsigned char *sph, *code;
    unsigned code_bytes, gprs;
};
#ifdef PROGRAM_INPUT_HEADER
#include PROGRAM_INPUT_HEADER
#else
static const unsigned char sph[128] = {1};
static const unsigned char code[16] = {2};
static const struct program_input triangle[] = {
    [OSVGPU_SHADER_VERTEX] = {sph, code, sizeof(code), 24},
    [OSVGPU_SHADER_GEOMETRY] = {sph, code, sizeof(code), 24},
    [OSVGPU_SHADER_PIXEL] = {sph, code, sizeof(code), 24},
};
#endif

struct packet {
    struct osvgpu_program_upload header;
    unsigned char image[OSVGPU_PROGRAM_IMAGE_LIMIT];
};

static struct packet *make_packet(unsigned stage)
{
    const struct program_input *input = &triangle[stage];
    uint32_t sph_words[32];
    size_t bytes;
    struct packet *packet = malloc(sizeof(*packet));
    assert(packet);
    memcpy(sph_words, input->sph, sizeof(sph_words));
    assert(osvgpu_shader_image_pack(sph_words, input->code, input->code_bytes,
                                   packet->image, sizeof(packet->image), &bytes) == 0);
    packet->header = (struct osvgpu_program_upload){
        OSVGPU_PROGRAM_UPLOAD_TAG, OSVGPU_PROGRAM_UPLOAD_VERSION,
        sizeof(packet->header), stage, input->gprs, bytes, 0
    };
    memset(packet->image + bytes, 0xa5, sizeof(packet->image) - bytes);
    return packet;
}

static void check_copy(const struct osvgpu_wddm_program *program, unsigned stage)
{
    const struct program_input *input = &triangle[stage];
    assert(program->header.stage == stage && program->header.gprs == input->gprs);
    assert(program->header.image_bytes == OSVGPU_SHADER_HEADER_BYTES + input->code_bytes);
    assert(!memcmp(program->image, input->sph, OSVGPU_SHADER_HEADER_BYTES));
    assert(!memcmp(program->image + OSVGPU_SHADER_HEADER_BYTES, input->code, input->code_bytes));
    for (size_t i = program->header.image_bytes; i < sizeof(program->image); ++i)
        assert(program->image[i] == 0);
}

int main(void)
{
    osvgpu_wddm_adapter adapter = {0}, other = {0};
    adapter.program_allocations.Flink = adapter.program_allocations.Blink =
        &adapter.program_allocations;
    other.program_allocations.Flink = other.program_allocations.Blink =
        &other.program_allocations;

    HANDLE handles[3];
    for (unsigned stage = 0; stage < 3; ++stage) {
        struct packet *packet = make_packet(stage);
        DXGK_ALLOCATIONINFO info = {
            packet, sizeof(packet->header) + packet->header.image_bytes, NULL
        };
        /* The stub supplies marshalled inline bytes exactly once per call. */
        struct create_args args = {
            .NumAllocations = 1, .pAllocationInfo = &info
        };
        const uint32_t valid_size = info.PrivateDriverDataSize;
        const struct osvgpu_program_upload valid = packet->header;
        info.PrivateDriverDataSize = sizeof(packet->header) - 1;
        assert(osvgpu_wddm_create_program_allocation(&adapter, &args) == STATUS_INVALID_PARAMETER);
        info.PrivateDriverDataSize = valid_size - 1;
        assert(osvgpu_wddm_create_program_allocation(&adapter, &args) == STATUS_INVALID_PARAMETER);
        info.PrivateDriverDataSize = valid_size;
        const struct osvgpu_program_upload bad[] = {
            {0x5047564f, 1, sizeof(valid), stage, 24, valid.image_bytes, 0},
            {valid.tag, 2, sizeof(valid), stage, 24, valid.image_bytes, 0},
            {valid.tag, 1, sizeof(valid) - 1, stage, 24, valid.image_bytes, 0},
            {valid.tag, 1, sizeof(valid), 3, 24, valid.image_bytes, 0},
            {valid.tag, 1, sizeof(valid), stage, 256, valid.image_bytes, 0},
            {valid.tag, 1, sizeof(valid), stage, 24, 4097, 0},
            {valid.tag, 1, sizeof(valid), stage, 24, valid.image_bytes, 1},
        };
        unsigned initial_acquired = acquired;
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
            packet->header = bad[i];
            assert(osvgpu_wddm_create_program_allocation(&adapter, &args) == STATUS_INVALID_PARAMETER);
            assert(!info.hAllocation && acquired == initial_acquired);
        }
        packet->header = valid;
        --packet->header.image_bytes;
        --info.PrivateDriverDataSize;
        unsigned initial_freed = freed;
        assert(osvgpu_wddm_create_program_allocation(&adapter, &args) == STATUS_INVALID_PARAMETER);
        assert(!info.hAllocation && acquired == initial_acquired + 1 && freed == initial_freed + 1);
        packet->header = valid;
        info.PrivateDriverDataSize = valid_size;
        fail_pool = 1;
        assert(osvgpu_wddm_create_program_allocation(&adapter, &args) == STATUS_INSUFFICIENT_RESOURCES);
        assert(!info.hAllocation && acquired == initial_acquired + 1);
        fail_pool = 0;
        assert(osvgpu_wddm_create_program_allocation(&adapter, &args) == STATUS_SUCCESS);
        handles[stage] = info.hAllocation;
        assert(handles[stage]);
        for (unsigned i = 0; i < stage; ++i)
            assert(handles[stage] != handles[i]);
        for (size_t i = 0; i < sizeof(*packet); ++i)
            ((volatile unsigned char *)packet)[i] = 0xa5;
        free(packet);
    }
    for (unsigned stage = 0; stage < 3; ++stage) {
        struct destroy_args args = {.NumAllocations = 1, .pAllocationList = &handles[stage]};
        assert(osvgpu_wddm_destroy_program_allocation(&other, &args) == STATUS_INVALID_PARAMETER);
        check_copy(handles[stage], stage);
        args.Flags.DestroyResource = 1;
        assert(osvgpu_wddm_destroy_program_allocation(&adapter, &args) == STATUS_INVALID_PARAMETER);
        check_copy(handles[stage], stage);
        args.Flags.DestroyResource = 0;
        assert(osvgpu_wddm_destroy_program_allocation(&adapter, &args) == STATUS_SUCCESS);
    }
    assert(acquired == 6 && freed == 6);
    assert(adapter.program_allocations.Flink == &adapter.program_allocations);
    assert(adapter.program_allocations.Blink == &adapter.program_allocations);
    return 0;
}
