
/* Proposed ABI and lifecycle model. The production miniport parser above
 * still rejects PROGRAM. No WDDM, GPU or backend calls are made here. */
#include <stdlib.h>

#define PROGRAM_TAG UINT32_C(0x5047524d)
enum { PROGRAM_VERSION = 1, STAGE_COUNT = 3 };
enum result { SUCCESS, INVALID_UPLOAD, OUT_OF_MEMORY, RELEASE_FAILED };

struct program_header {
    uint32_t tag, version, header_bytes, stage, gprs, image_bytes, reserved;
};
_Static_assert(sizeof(struct program_header) == 28, "fixture wire header");

struct program_packet {
    struct program_header header;
    unsigned char image[PAGE_SIZE];
};
_Static_assert(offsetof(struct program_packet, image) == sizeof(struct program_header),
               "fixture wire payload");

struct program_allocation {
    uint32_t handle;
    const unsigned char *image;
};

struct program_device {
    struct program_allocation stages[STAGE_COUNT];
    unsigned acquired, freed, published, retired;
    int fail_allocate, fail_validate;
    uint32_t fail_release_handle;
    uint32_t pending_release[STAGE_COUNT];
};

struct allocate_call {
    const void *runtime_resource, *system_memory, *private_data;
    size_t private_bytes;
    unsigned count;
    uint32_t handle;
};

struct deallocate_call {
    const void *runtime_resource;
    unsigned count;
    const uint32_t *handles;
};

static uint32_t next_handle = 1;

/* Device-private, one PROGRAM per stage in this fixture. The shared
 * packer provides framing only. It does not authenticate GPU code. */
static enum result program_allocate(struct program_device *device, struct allocate_call *call)
{
    struct program_header header;
    if (call->runtime_resource || call->system_memory || call->count != 1 ||
        !call->private_data || call->private_bytes < sizeof(header) || call->handle)
        return INVALID_UPLOAD;

    memcpy(&header, call->private_data, sizeof(header));
    if (header.tag != PROGRAM_TAG || header.version != PROGRAM_VERSION ||
        header.header_bytes != sizeof(header) || header.stage >= STAGE_COUNT ||
        !header.gprs || header.gprs > 255 || header.reserved ||
        header.image_bytes <= OSVGPU_SHADER_HEADER_BYTES || header.image_bytes > PAGE_SIZE ||
        call->private_bytes - sizeof(header) != header.image_bytes)
        return INVALID_UPLOAD;

    struct program_allocation *allocation = &device->stages[header.stage];
    if (allocation->handle)
        return INVALID_UPLOAD;
    if (device->fail_allocate)
        return OUT_OF_MEMORY;

    unsigned char *image = aligned_alloc(PAGE_SIZE, PAGE_SIZE);
    if (!image)
        return OUT_OF_MEMORY;
    ++device->acquired;
    memset(image, 0, PAGE_SIZE);
    memcpy(image, (const unsigned char *)call->private_data + sizeof(header), header.image_bytes);

    size_t allocation_bytes;
    if (osvgpu_shader_image_size(header.image_bytes - OSVGPU_SHADER_HEADER_BYTES,
            PAGE_SIZE, &allocation_bytes) || device->fail_validate) {
        free(image);
        ++device->freed;
        return INVALID_UPLOAD;
    }

    allocation->image = image;
    allocation->handle = next_handle++;
    call->handle = allocation->handle;
    ++device->published;
    return SUCCESS;
}

static enum result program_deallocate(struct program_device *device,
    const struct deallocate_call *call)
{
    if (call->runtime_resource || call->count != 1 || !call->handles || !call->handles[0])
        return INVALID_UPLOAD;

    for (unsigned stage = 0; stage < STAGE_COUNT; ++stage) {
        struct program_allocation *allocation = &device->stages[stage];
        if (allocation->handle != call->handles[0])
            continue;
        if (device->fail_release_handle == allocation->handle)
            return RELEASE_FAILED;
        free((void *)allocation->image);
        *allocation = (struct program_allocation){0};
        ++device->freed;
        ++device->retired;
        return SUCCESS;
    }
    return INVALID_UPLOAD;
}

struct program_input {
    const void *sph, *code;
    uint32_t code_bytes, gprs;
};

#include "triangle_inputs.h"

static struct program_input get_fixture_input(uint32_t stage, uint32_t sph[32], uint32_t code[4])
{
#ifdef VERIFIED_TRIANGLE
    (void)sph;
    (void)code;
    return triangle[stage];
#else
    sph[0] = 0x10000001u | (stage << 10);
    sph[1] = stage;
    code[0] = stage + 1;
    code[1] = 2;
    code[2] = 3;
    code[3] = 4;
    return (struct program_input){sph, code, 4 * sizeof(*code), 16};
#endif
}

static size_t pack_program(struct program_packet *packet, uint32_t stage)
{
    uint32_t fixture_sph[32] = {0}, fixture_code[4];
    const struct program_input input = get_fixture_input(stage, fixture_sph, fixture_code);
    uint32_t sph[32];
    memcpy(sph, input.sph, sizeof(sph));
    size_t used;
    assert(!osvgpu_shader_image_pack(sph, input.code, input.code_bytes, packet->image,
                                    sizeof(packet->image), &used));
    assert(used == sizeof(sph) + input.code_bytes);
    packet->header = (struct program_header){
        PROGRAM_TAG, PROGRAM_VERSION, sizeof(packet->header), stage, input.gprs, (uint32_t)used, 0
    };
    memset(packet->image + used, 0xa5, sizeof(packet->image) - used);
    return sizeof(packet->header) + used;
}

static uint32_t upload_stage(struct program_device *device, uint32_t stage,
    enum result expected)
{
    struct program_packet *packet = malloc(sizeof(*packet));
    assert(packet);
    struct allocate_call call = {
        .private_data = packet, .private_bytes = pack_program(packet, stage), .count = 1
    };
    assert(classify(packet, call.private_bytes) == rejected);
    assert(program_allocate(device, &call) == expected);
    assert((call.handle != 0) == (expected == SUCCESS));
    if (call.handle)
        assert(device->stages[stage].image != packet->image);
    volatile unsigned char *caller_bytes = (volatile unsigned char *)packet;
    for (size_t i = 0; i < sizeof(*packet); ++i)
        caller_bytes[i] = 0xa5;
    free(packet);
    return call.handle;
}

static void check_image(const struct program_device *device, uint32_t stage)
{
    uint32_t fixture_sph[32] = {0}, fixture_code[4];
    const struct program_input input = get_fixture_input(stage, fixture_sph, fixture_code);
    const struct program_allocation *allocation = &device->stages[stage];
    assert(allocation->handle && allocation->image &&
           (uintptr_t)allocation->image % PAGE_SIZE == 0);
    assert(!memcmp(allocation->image, input.sph, OSVGPU_SHADER_HEADER_BYTES));
    assert(!memcmp(allocation->image + OSVGPU_SHADER_HEADER_BYTES, input.code, input.code_bytes));
    for (size_t i = OSVGPU_SHADER_HEADER_BYTES + input.code_bytes; i < PAGE_SIZE; ++i)
        assert(allocation->image[i] == 0);
}

static enum result release_stage(struct program_device *device, uint32_t *handle)
{
    const struct deallocate_call call = {.count = 1, .handles = handle};
    const enum result result = program_deallocate(device, &call);
    if (result == SUCCESS)
        *handle = 0;
    return result;
}

static void retry_cleanup(struct program_device *device)
{
    for (unsigned stage = 0; stage < STAGE_COUNT; ++stage) {
        uint32_t *handle = &device->pending_release[stage];
        if (*handle)
            (void)release_stage(device, handle);
    }
}

static void reject_upload(struct program_device *device, const void *data, size_t bytes)
{
    struct allocate_call call = {.private_data = data, .private_bytes = bytes, .count = 1};
    assert(program_allocate(device, &call) == INVALID_UPLOAD);
    assert(!call.handle && !device->published);
}

static void test_malformed_uploads(void)
{
    struct program_device device = {0};
    struct program_packet packet;
    const size_t bytes = pack_program(&packet, OSVGPU_SHADER_VERTEX);
    const struct program_header header = packet.header;
    const struct program_header malformed[] = {
        {OSVGPU_QUALIFY_PROGRAM_MAGIC, PROGRAM_VERSION, sizeof(header), 1, 16, 144, 0},
        {PROGRAM_TAG, 0, sizeof(header), 1, 16, 144, 0},
        {PROGRAM_TAG, PROGRAM_VERSION, sizeof(header) - 1, 1, 16, 144, 0},
        {PROGRAM_TAG, PROGRAM_VERSION, sizeof(header), STAGE_COUNT, 16, 144, 0},
        {PROGRAM_TAG, PROGRAM_VERSION, sizeof(header), 1, 0, 144, 0},
        {PROGRAM_TAG, PROGRAM_VERSION, sizeof(header), 1, 256, 144, 0},
        {PROGRAM_TAG, PROGRAM_VERSION, sizeof(header), 1, 16, PAGE_SIZE + 16, 0},
        {PROGRAM_TAG, PROGRAM_VERSION, sizeof(header), 1, 16, OSVGPU_SHADER_HEADER_BYTES, 0},
        {PROGRAM_TAG, PROGRAM_VERSION, sizeof(header), 1, 16, 144, 1},
    };
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
        packet.header = malformed[i];
        reject_upload(&device, &packet, bytes);
    }
    packet.header = header;
    reject_upload(&device, NULL, bytes);
    reject_upload(&device, &packet, sizeof(header) - 1);
    reject_upload(&device, &packet, bytes - 1);
    reject_upload(&device, &packet, bytes + 1);
    struct osvgpu_qualify_program_upload legacy = {
        .magic = OSVGPU_QUALIFY_PROGRAM_MAGIC, .stage = header.stage,
        .gprs = header.gprs, .image_bytes = header.image_bytes
    };
    memcpy(legacy.image, packet.image, legacy.image_bytes);
    reject_upload(&device, &legacy,
                  offsetof(struct osvgpu_qualify_program_upload, image) + legacy.image_bytes);

    struct allocate_call call = {
        .system_memory = &packet, .private_data = &packet, .private_bytes = bytes, .count = 1
    };
    assert(program_allocate(&device, &call) == INVALID_UPLOAD);
    call.system_memory = NULL;
    call.runtime_resource = &packet;
    assert(program_allocate(&device, &call) == INVALID_UPLOAD);
    call.runtime_resource = NULL;
    call.count = 2;
    assert(program_allocate(&device, &call) == INVALID_UPLOAD);
    assert(!call.handle && !device.acquired && !device.freed);

    --packet.header.image_bytes;
    reject_upload(&device, &packet, bytes - 1);
    assert(device.acquired == 1 && device.freed == 1);
}

static void test_program_lifetime(void)
{
    const unsigned stages[] = {OSVGPU_SHADER_VERTEX, OSVGPU_SHADER_GEOMETRY, OSVGPU_SHADER_PIXEL};
    struct program_device device = {0}, other = {0};
    uint32_t handles[STAGE_COUNT];
    for (unsigned i = 0; i < STAGE_COUNT; ++i)
        handles[i] = upload_stage(&device, stages[i], SUCCESS);
    const struct draw_device bound = {.shaders = {
        &device.stages[OSVGPU_SHADER_PIXEL],
        &device.stages[OSVGPU_SHADER_VERTEX],
        &device.stages[OSVGPU_SHADER_GEOMETRY],
    }};
    assert(public_geometry_gate(&bound) == -1);
    assert(public_geometry_gate(&(struct draw_device){0}) == 0);
    assert(!upload_stage(&device, stages[0], INVALID_UPLOAD));
    uint32_t foreign = upload_stage(&other, stages[0], SUCCESS);
    assert(foreign != handles[0]);
    assert(other.stages[stages[0]].image != device.stages[stages[0]].image);
    for (unsigned i = 0; i < STAGE_COUNT; ++i) {
        check_image(&device, stages[i]);
        for (unsigned j = 0; j < i; ++j)
            assert(handles[i] != handles[j] &&
                   device.stages[stages[i]].image != device.stages[stages[j]].image);
    }
    uint32_t stale = handles[0];
    assert(release_stage(&other, &handles[0]) == INVALID_UPLOAD && handles[0] == stale);
    assert(release_stage(&device, &foreign) == INVALID_UPLOAD);
    check_image(&other, stages[0]);
    for (unsigned i = 0; i < STAGE_COUNT; ++i)
        assert(release_stage(&device, &handles[i]) == SUCCESS && !handles[i]);
    assert(release_stage(&device, &stale) == INVALID_UPLOAD);
    uint32_t replacement = upload_stage(&device, stages[0], SUCCESS);
    assert(replacement != stale && release_stage(&device, &stale) == INVALID_UPLOAD);
    check_image(&device, stages[0]);
    assert(release_stage(&device, &replacement) == SUCCESS);
    assert(release_stage(&other, &foreign) == SUCCESS);
    assert(device.acquired == 4 && device.freed == 4 &&
           device.published == 4 && device.retired == 4);
    assert(other.acquired == 1 && other.freed == 1 && other.retired == 1);
    for (unsigned stage = 0; stage < STAGE_COUNT; ++stage) {
        assert(!device.stages[stage].image && !device.stages[stage].handle);
        assert(!other.stages[stage].image && !other.stages[stage].handle);
    }
}

static void test_partial_program_set(void)
{
    struct program_device device = {0};
    uint32_t vs = upload_stage(&device, OSVGPU_SHADER_VERTEX, SUCCESS);
    device.fail_allocate = 1;
    assert(!upload_stage(&device, OSVGPU_SHADER_GEOMETRY, OUT_OF_MEMORY));
    assert(device.acquired == 1 && !device.freed && device.published == 1);
    device.fail_allocate = 0;
    uint32_t gs = upload_stage(&device, OSVGPU_SHADER_GEOMETRY, SUCCESS);
    device.fail_validate = 1;
    assert(!upload_stage(&device, OSVGPU_SHADER_PIXEL, INVALID_UPLOAD));
    assert(device.acquired == 3 && device.freed == 1 && device.published == 2);
    assert(!device.stages[OSVGPU_SHADER_PIXEL].image && !device.stages[OSVGPU_SHADER_PIXEL].handle);

    device.pending_release[OSVGPU_SHADER_VERTEX] = vs;
    device.pending_release[OSVGPU_SHADER_GEOMETRY] = gs;
    device.fail_release_handle = gs;
    retry_cleanup(&device);
    retry_cleanup(&device);
    assert(!device.pending_release[OSVGPU_SHADER_VERTEX]);
    assert(device.pending_release[OSVGPU_SHADER_GEOMETRY] == gs);
    assert(device.freed == 2 && device.retired == 1);
    check_image(&device, OSVGPU_SHADER_GEOMETRY);
    device.fail_release_handle = 0;
    retry_cleanup(&device);
    retry_cleanup(&device);
    assert(!device.pending_release[OSVGPU_SHADER_GEOMETRY]);
    assert(release_stage(&device, &gs) == INVALID_UPLOAD);
    assert(device.acquired == 3 && device.freed == 3 && device.retired == 2);
    for (unsigned stage = 0; stage < STAGE_COUNT; ++stage) {
        assert(!device.pending_release[stage]);
        assert(!device.stages[stage].image && !device.stages[stage].handle);
    }
}

int main(void)
{
    test_allocation_formats();
    test_render_target_admission();
    test_malformed_uploads();
    test_program_lifetime();
    test_partial_program_set();
    return 0;
}
